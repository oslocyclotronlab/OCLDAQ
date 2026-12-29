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

  function redrawWithTheme(draw) {
    new MutationObserver(draw).observe(document.documentElement, { attributeFilter: ["data-theme"] });
    window.matchMedia("(prefers-color-scheme: dark)").addEventListener("change", draw);
  }

  function times(n, step) { return Array.from({ length: n }, function (_, i) { return i * step; }); }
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
    redrawWithTheme(function () { view.draw(); });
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
    var filters = root.querySelector("form.filters"), fitPanel = root.querySelector(".fit");
    var facts = root.querySelector(".facts"), results = fitPanel.querySelector(".results");

    var view = new PlotView(function () { find("whole").disabled = !view.zoom; });
    var labels = { adc: ["µs", "ADC units"], event: ["µs", "ADC units"], energy: ["bin", "Counts"], baselines: ["ms", "Baseline"] }[kind];
    var main = new Plot(find("main"), view, { xLabel: labels[0], yLabel: labels[1] });
    var timing = isTrace ? new Plot(find("timing"), view, { xLabel: "µs", yLabel: "Trigger filter and CFD, ADC units" }) : null;
    var energy = isTrace ? new Plot(find("energy"), view, { xLabel: "µs", yLabel: "Energy filter, ADC units" }) : null;

    var answer = null;   // the newest measurement
    var shown = null;    // what the main plot shows: {x, y, shape, counts}
    var collected = [];  // baselines from all measurements
    var fits = [];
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
      find("fit").disabled = false;
    }

    function drawMain() {
      if (!shown) return;
      var series = [{ x: shown.x, y: shown.y, color: "--accent-fill", shape: shown.shape }];
      fits.forEach(function (fit) {
        series.push({ x: fit.x, y: fit.y, color: "--text", shape: "line", width: 2 });
      });
      main.log = ticked("log");
      main.show({
        series: series,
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

    function number(value) { return Number.isInteger(value) ? String(value) : value.toFixed(2); }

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
      facts.replaceChildren();
      list.forEach(function (item) {
        var row = document.createElement("div");
        var name = document.createElement("dt"), value = document.createElement("dd");
        name.textContent = item[0];
        value.textContent = item[1];
        row.append(name, value);
        facts.append(row);
      });
      main.canvas.setAttribute("aria-label", "Plot of " + list.map(function (item) { return item.join(" "); }).join(", "));
    }

    // --- fits ---

    var chooser = fitPanel.querySelector("select"), starts = fitPanel.querySelector(".starts");
    var decayTime = null;
    function chosen() { return Analysis.functions[chooser.value]; }
    function showFunction() {
      fitPanel.querySelector(".formula").textContent = chosen().formula;
      starts.replaceChildren();
      chosen().names.forEach(function (name) {
        var label = document.createElement("label"), input = document.createElement("input");
        label.textContent = name + " ";
        input.type = "text";
        input.placeholder = "auto";
        label.append(input);
        starts.append(label);
      });
    }
    function errorText(value, error) { // two digits of the error
      var digits = Math.min(12, Math.max(0, 1 - Math.floor(Math.log10(error))));
      return Number.isFinite(digits) ? value.toFixed(digits) + " ± " + error.toFixed(digits) : String(value);
    }
    function field(name) {
      var text = fitPanel.querySelector('[name="' + name + '"]').value.trim().replace(",", ".");
      return text === "" ? NaN : Number(text);
    }
    function doFit() {
      var message = fitPanel.querySelector(".fit-message");
      message.textContent = "";
      // What is typed goes before what is visible.
      var from = field("from"), to = field("to");
      if (Number.isNaN(from)) from = view.zoom ? view.zoom[0] : -Infinity;
      if (Number.isNaN(to)) to = view.zoom ? view.zoom[1] : Infinity;
      var x = [], y = [];
      shown.x.forEach(function (value, i) {
        if (value >= from && value <= to) { x.push(value); y.push(shown.y[i]); }
      });
      var start = Array.from(starts.querySelectorAll("input")).map(function (input) {
        var text = input.value.trim().replace(",", ".");
        return text === "" ? NaN : Number(text);
      });
      var result;
      try {
        result = Analysis.fit(chooser.value, x, y, { counts: shown.counts, start: start });
      } catch (error) {
        message.textContent = error.message;
        return;
      }
      var curve = times(501, (x[x.length - 1] - x[0]) / 500).map(function (d) { return x[0] + d; });
      fits.push({ x: curve, y: curve.map(result.at) });
      var line = document.createElement("li");
      var unit = main.options.xLabel === "µs" || main.options.xLabel === "ms" ? " " + main.options.xLabel : "";
      var parts = result.names.map(function (name, i) {
        return name + " = " + errorText(result.values[i], result.errors[i]) + ("τμσ".includes(name) ? unit : "");
      });
      if (chooser.value !== "exponential") {
        parts.push("FWHM = " + errorText(2.3548 * result.values[2], 2.3548 * result.errors[2]) + unit);
        if (kind === "energy") parts.push("resolution " + (235.48 * result.values[2] / result.values[1]).toFixed(2) + " %");
      }
      if (result.chi2 !== null) parts.push("χ²/ndf = " + result.chi2.toFixed(1) + "/" + result.freedom);
      line.textContent = chosen().title + " from " + number(x[0]) + " to " + number(x[x.length - 1]) + ": " + parts.join(", ");
      results.append(line);
      find("clear").disabled = false;
      if (isTrace && chooser.value === "exponential" && result.values[1] > 0) {
        decayTime = result.values[1];
        find("use-decay").hidden = false;
      }
      drawMain();
    }
    function clearFits() {
      fits = [];
      results.replaceChildren();
      find("clear").disabled = true;
      if (find("use-decay")) find("use-decay").hidden = true;
      drawMain();
    }
    if (kind === "adc" || kind === "event") chooser.value = "exponential";
    else chooser.value = "gauss1";
    showFunction();
    chooser.addEventListener("change", showFunction);
    find("fit").addEventListener("click", doFit);
    find("clear").addEventListener("click", clearFits);

    // --- saving ---

    function download(blob, extension) {
      var link = document.createElement("a");
      link.href = URL.createObjectURL(blob);
      link.download = root.dataset.file + extension;
      link.click();
      setTimeout(function () { URL.revokeObjectURL(link.href); }, 1000);
    }
    function saveTable() {
      var names = [main.options.xLabel, main.options.yLabel], columns = [shown.x, shown.y];
      if (analysis) {
        names.push("Trigger filter", "CFD", "Energy filter");
        columns.push(analysis.trigger, analysis.cfd, analysis.energy);
      }
      var lines = [names.join(",")];
      shown.x.forEach(function (_, i) {
        lines.push(columns.map(function (column) {
          return Number.isNaN(column[i]) ? "" : String(Number(column[i].toFixed(6)));
        }).join(","));
      });
      download(new Blob([lines.join("\n") + "\n"], { type: "text/csv" }), ".csv");
    }
    function savePicture() {
      view.cursor = null;
      view.draw();
      var parts = view.plots.map(function (plot) { return plot.canvas; }).filter(function (c) { return c.clientWidth > 0; });
      var picture = document.createElement("canvas");
      picture.width = parts[0].width;
      picture.height = parts.reduce(function (sum, c) { return sum + c.height; }, 0);
      var c = picture.getContext("2d"), y = 0;
      c.fillStyle = getComputedStyle(document.documentElement).getPropertyValue("--surface");
      c.fillRect(0, 0, picture.width, picture.height);
      parts.forEach(function (part) { c.drawImage(part, 0, y); y += part.height; });
      picture.toBlob(function (blob) { download(blob, ".png"); });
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
        clearFits();
        view.setZoom(null); // the x axis is another one
        refresh();
      });
      find("reset").addEventListener("click", function () {
        collected = answer ? answer.samples.slice() : [];
        clearFits();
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
    redrawWithTheme(function () { view.draw(); });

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
      if (isTrace && fits.length > 0) clearFits(); // they belong to the old trace
      refresh();
      return { text: kind === "adc" && ticked("pulse") && !newest.pulse ? "No pulse was found within 2 s. This is the last trace." : "" };
    }
    new Measurement(root, function () { return root.dataset.url + (ticked("pulse") ? "?pulse=1" : ""); }, show);
  }

  var one = document.getElementById("scope"), all = document.getElementById("overview");
  if (one) channel(one);
  if (all) overview(all);
})();
