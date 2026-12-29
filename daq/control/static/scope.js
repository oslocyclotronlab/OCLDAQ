// The scope pages (templates/scope.html and overview.html): gets measurements
// from the server and shows them. The calculations are in analysis.js.
(function () {
  "use strict";

  // --- repeated measurements, on both pages ---

  // Gets measurements from `url()`. `show(answer)` returns a text to show, and
  // false in `again` if the answer was no result yet.
  function Measurement(root, url, show) {
    var self = this;
    this.root = root;
    this.url = url;
    this.show = show;
    this.busy = false;
    this.timer = null;
    this.message = root.querySelector(".scope-message");
    this.single = root.querySelector('[data-scope="single"]');
    this.button = root.querySelector('[data-scope="continuous"]');
    this.continuous = root.dataset.live === "yes"; // something is running now
    try { // also when another channel is chosen
      this.continuous = this.continuous || sessionStorage.getItem("ocldaq-scope-continuous") === "yes";
    } catch (e) { /* storage blocked */ }
    this.single.addEventListener("click", function () { self.measure(); });
    this.button.addEventListener("click", function () { self.setContinuous(!self.continuous); });
    this.update();
    this.measure();
  }
  Measurement.prototype.say = function (text, isError) {
    this.message.textContent = text || "\u00a0";
    this.message.classList.toggle("error", Boolean(isError));
  };
  Measurement.prototype.update = function () {
    this.button.setAttribute("aria-pressed", String(this.continuous));
    this.button.textContent = this.continuous ? "Pause" : "Continuous";
    this.single.disabled = this.continuous;
  };
  Measurement.prototype.setContinuous = function (yes) {
    this.continuous = yes;
    try { sessionStorage.setItem("ocldaq-scope-continuous", yes ? "yes" : "no"); } catch (e) { /* ignore */ }
    this.update();
    clearTimeout(this.timer);
    if (yes) this.measure();
  };
  Measurement.prototype.measure = function () {
    if (this.busy) return;
    var self = this, wait = 500, again = false;
    clearTimeout(this.timer);
    this.busy = true;
    fetch(this.url()).then(function (response) { return response.json(); }).then(function (answer) {
      if (answer.error) {
        self.say(answer.error, true);
        wait = 2000;
        return;
      }
      var result = self.show(answer);
      again = result.again;
      self.say(result.text);
    }).catch(function (error) {
      if (!(error instanceof TypeError)) console.error(error);
      self.say("No contact with the web server.", true);
      wait = 2000;
    }).then(function () {
      self.busy = false;
      if (self.continuous || again) self.timer = setTimeout(function () { self.next(); }, wait);
    });
  };
  // Do not disturb the modules for a page that nobody looks at.
  Measurement.prototype.next = function () {
    var self = this;
    if (document.hidden) this.timer = setTimeout(function () { self.next(); }, 1000);
    else this.measure();
  };

  var times = Panel.times, number = Panel.number;
  // The bins of a histogram that starts at 0.
  function middles(n, bin) { return Array.from({ length: n }, function (_, i) { return (i + 0.5) * bin; }); }

  // A round bin width that gives about 100 bins, but not less than `smallest`.
  function binWidth(values) {
    var mean = 0, squares = 0;
    values.forEach(function (v) { mean += v / values.length; });
    values.forEach(function (v) { squares += (v - mean) * (v - mean) / values.length; });
    var raw = Math.sqrt(squares) / 8 || 1, power = Math.pow(10, Math.floor(Math.log10(raw)));
    return raw < 2 * power ? power : raw < 5 * power ? 2 * power : 5 * power;
  }

  // --- all channels of a module ---

  function overview(root) {
    var kind = root.dataset.kind, view = new PlotView();
    var plots = Array.from(root.querySelectorAll("canvas")).map(function (canvas) {
      return new Plot(canvas, view, { small: true });
    });
    Panel.redrawWithTheme(function () { view.draw(); });
    var log = root.querySelector('[data-scope="log"]');
    function show(answer) {
      if (answer.channels.length === 0) return { text: "No energies have been measured in this module yet." };
      answer.channels.forEach(function (channel, i) {
        var x, y = channel.samples, shape = kind === "adc" ? "line" : "steps";
        if (kind === "adc") {
          x = times(y.length, channel.step_us);
        } else if (kind === "energy") {
          x = middles(y.length, channel.bin);
        } else {
          var histogram = Analysis.histogram(y, binWidth(y));
          x = histogram.x;
          y = histogram.y;
        }
        // Not Math.min(...y): that has a limit on the number of values.
        var low = Infinity, high = -Infinity, sum = 0;
        y.forEach(function (value) { low = Math.min(low, value); high = Math.max(high, value); sum += value; });
        var text = kind === "adc" ? low + " – " + high : kind === "energy" ? sum + " counts"
          : "σ " + spread(channel.samples).toFixed(1);
        root.querySelector('[data-value="' + i + '"]').textContent = text;
        plots[i].view = { zoom: null, cursor: null, drag: null }; // each has its own range of x
        plots[i].log = Boolean(log && log.checked);
        plots[i].show({ series: [{ x: x, y: y, color: "--accent-fill", shape: shape, width: 1 }] });
      });
      return { text: "" };
    }
    if (log) log.addEventListener("change", function () {
      plots.forEach(function (plot) { plot.log = log.checked; plot.draw(); });
    });
    new Measurement(root, function () { return root.dataset.url; }, show);
  }

  function spread(values) {
    var mean = 0, squares = 0;
    values.forEach(function (v) { mean += v / values.length; });
    values.forEach(function (v) { squares += (v - mean) * (v - mean) / values.length; });
    return Math.sqrt(squares);
  }

  // --- one channel ---

  function channel(root) {
    var kind = root.dataset.kind;
    function find(name) { return root.querySelector('[data-scope="' + name + '"]'); }
    function ticked(name) { return Boolean(find(name) && find(name).checked); }
    var isTrace = kind === "adc" || kind === "event";
    var filters = root.querySelector("form.filters");

    var view = new PlotView(function () { find("whole").disabled = !view.zoom; });
    var labels = { adc: ["µs", "ADC units"], event: ["µs", "ADC units"], energy: ["bin", "Counts"], baselines: ["ms", "Baseline"] }[kind];
    var main = new Plot(find("main"), view, { xLabel: labels[0], yLabel: labels[1] });
    var timing = isTrace ? new Plot(find("timing"), view, { xLabel: "µs", yLabel: "Trigger filter and CFD, ADC units" }) : null;
    var energy = isTrace ? new Plot(find("energy"), view, { xLabel: "µs", yLabel: "Energy filter, ADC units" }) : null;

    var answer = null;   // the newest measurement
    var shown = null;    // what the main plot shows: {x, y, shape, counts}
    var collected = [];  // baselines from all measurements
    var analysis = null;

    // --- drawing ---

    function refresh() {
      if (!answer) return;
      if (isTrace) {
        shown = { x: times(answer.samples.length, answer.step_us), y: answer.samples, shape: "line", counts: false };
      } else if (kind === "energy") {
        shown = { x: middles(answer.samples.length, 1), y: answer.samples, shape: "steps", counts: true };
      } else if (ticked("histogram")) {
        var h = Analysis.histogram(collected, binWidth(collected));
        shown = { x: h.x, y: h.y, shape: "steps", counts: true };
      } else {
        shown = { x: answer.times_s.map(function (t) { return t * 1000; }), y: answer.samples, shape: "dots", counts: false };
      }
      if (kind === "baselines") {
        main.options.xLabel = shown.counts ? "Baseline" : "ms";
        main.options.yLabel = shown.counts ? "Counts" : "Baseline";
      }
      analyze();
      drawMain();
      showFacts();
      find("csv").disabled = find("picture").disabled = false;
      fits.enable();
    }

    function drawMain() {
      if (!shown) return;
      var series = [{ x: shown.x, y: shown.y, color: "--accent-fill", shape: shown.shape }];
      main.log = ticked("log");
      main.show({
        series: series.concat(fits.curves),
        marks: analysis ? analysis.triggers.map(function (i) { return shown.x[i]; }) : [],
        range: ticked("range") ? [0, Number(root.dataset.maximum)] : null
      });
    }

    function analyze() {
      analysis = null;
      var on = isTrace && ticked("analyze"), text = "";
      root.querySelectorAll(".analysis").forEach(function (part) { part.hidden = !on; });
      if (!on || !answer) return;
      var p = {}, wrong = false;
      filters.querySelectorAll("input[data-name]").forEach(function (input) {
        p[input.dataset.name] = Number(input.value.replace(",", "."));
        wrong = wrong || input.value.trim() === "" || !(p[input.dataset.name] >= 0);
      });
      if (wrong) {
        text = "The filters must be numbers that are not negative.";
        timing.show(null);
        energy.show(null);
      } else {
        analysis = Analysis.analyze(answer.samples, answer.step_us, p);
        text = analysis.warnings.join(" ");
        var marks = analysis.triggers.map(function (i) { return shown.x[i]; });
        timing.show({
          series: [{ x: shown.x, y: analysis.trigger, color: "--accent-fill", shape: "line", name: "Trigger" },
            { x: shown.x, y: analysis.cfd, color: "--series-2", shape: "line", name: "CFD" }],
          levels: p.TRIGGER_THRESHOLD > 0 ? [{ y: p.TRIGGER_THRESHOLD, label: "Threshold" }] : [],
          marks: marks
        });
        energy.show({ series: [{ x: shown.x, y: analysis.energy, color: "--accent-fill", shape: "line" }], marks: marks });
      }
      root.querySelector(".analysis-message").textContent = text;
    }

    function showFacts() {
      var y = answer.samples, low = Infinity, high = -Infinity, sum = 0, list;
      y.forEach(function (value) { low = Math.min(low, value); high = Math.max(high, value); sum += value; });
      if (kind === "event") {
        list = [["Energy", String(answer.energy)], ["Time in the run", answer.seconds.toFixed(3) + " s"],
          ["Pile-up", answer.pile_up ? "Yes" : "No"], ["Out of range", answer.out_of_range ? "Yes" : "No"],
          ["Lowest", number(low)], ["Highest", number(high)]];
      } else if (kind === "energy") {
        list = [["Counts", String(sum)], ["Measured for", answer.seconds.toFixed(0) + " s"]];
      } else {
        list = [["Mean", (sum / y.length).toFixed(1)], ["Standard deviation", spread(y).toFixed(1)],
          ["Lowest", number(low)], ["Highest", number(high)]];
        if (kind === "baselines") list.push(["In the histogram", String(collected.length)]);
      }
      if (analysis) {
        list.push(["Triggers", String(analysis.triggers.length)]);
        var heights = analysis.heights.filter(function (h) { return !Number.isNaN(h); });
        if (heights.length > 0)
          list.push(["Heights from the energy filter", heights.slice(0, 4).map(function (h) { return h.toFixed(0); }).join(", ") + (heights.length > 4 ? " …" : "")]);
      }
      Panel.facts(root.querySelector(".facts"), list);
      main.canvas.setAttribute("aria-label", "Plot of " + list.map(function (item) { return item.join(" "); }).join(", "));
    }

    // --- fits ---

    var decayTime = null;
    var fits = new Panel.Fits(root, {
      first: isTrace ? "exponential" : "gauss1",
      shown: function () { return shown; },
      zoom: function () { return view.zoom; },
      unit: function () { return ["µs", "ms"].includes(main.options.xLabel) ? " " + main.options.xLabel : ""; },
      resolution: kind === "energy",
      changed: drawMain,
      fitted: function (name, result) {
        if (!isTrace || name !== "exponential" || !(result.values[1] > 0)) return;
        decayTime = result.values[1];
        find("use-decay").hidden = false;
      },
      cleared: function () { if (find("use-decay")) find("use-decay").hidden = true; }
    });

    // --- saving ---

    function saveTable() {
      var names = [main.options.xLabel, main.options.yLabel], columns = [shown.x, shown.y];
      if (analysis) {
        names.push("Trigger filter", "CFD", "Energy filter");
        columns.push(analysis.trigger, analysis.cfd, analysis.energy);
      }
      Panel.download(Panel.table(names, columns), root.dataset.file + ".csv");
    }
    function savePicture() {
      view.cursor = null;
      view.draw();
      Panel.picture(view.plots.map(function (plot) { return plot.canvas; }), function (blob) { Panel.download(blob, root.dataset.file + ".png"); });
    }
    find("csv").addEventListener("click", saveTable);
    find("picture").addEventListener("click", savePicture);

    // --- controls ---

    find("whole").addEventListener("click", function () { view.setZoom(null); });
    ["range", "log"].forEach(function (name) {
      if (find(name)) find(name).addEventListener("change", drawMain);
    });
    if (find("histogram")) {
      find("histogram").addEventListener("change", function () {
        fits.clear();
        view.setZoom(null); // the x axis is another one
        refresh();
      });
      find("reset").addEventListener("click", function () {
        collected = answer ? answer.samples.slice() : [];
        fits.clear();
        refresh();
      });
    }
    if (isTrace) {
      try { find("analyze").checked = sessionStorage.getItem("ocldaq-scope-analyze") === "yes"; } catch (e) { /* ignore */ }
      find("analyze").addEventListener("change", function () {
        try { sessionStorage.setItem("ocldaq-scope-analyze", ticked("analyze") ? "yes" : "no"); } catch (e) { /* ignore */ }
        root.querySelectorAll(".analysis").forEach(function (part) { part.hidden = !ticked("analyze"); });
        refresh();
      });
      filters.addEventListener("input", refresh);
      filters.addEventListener("reset", function () { setTimeout(refresh); }); // the values are reset after this event
      find("use-decay").addEventListener("click", function () {
        filters.querySelector('[data-name="TAU"]').value = decayTime.toPrecision(5);
        find("analyze").checked = true;
        find("analyze").dispatchEvent(new Event("change"));
      });
      root.querySelectorAll(".analysis").forEach(function (part) { part.hidden = !ticked("analyze"); });
    }
    Panel.redrawWithTheme(function () { view.draw(); });

    function show(newest) {
      if (newest.samples.length === 0) {
        // Also a single event is waited for.
        if (kind === "event") return { text: "Waiting for an event with a trace …", again: true };
        return { text: root.dataset.live === "yes" ? "Waiting for the first histogram …" : "No energies have been measured in this module yet." };
      }
      answer = newest;
      if (kind === "baselines") {
        collected = collected.concat(newest.samples);
        if (collected.length > 1e6) collected = collected.slice(-1e6);
      }
      if (isTrace && fits.curves.length > 0) fits.clear(); // they belong to the old trace
      refresh();
      return { text: kind === "adc" && ticked("pulse") && !newest.pulse ? "No pulse was found within 2 s. This is the last trace." : "" };
    }
    new Measurement(root, function () { return root.dataset.url + (ticked("pulse") ? "?pulse=1" : ""); }, show);
  }

  var one = document.getElementById("scope"), all = document.getElementById("overview");
  if (one) channel(one);
  if (all) overview(all);
})();
