// The histogram page (templates/histograms.html).
(function () {
  "use strict";
  var root = document.getElementById("histogram");
  if (!root) return;
  function find(name) { return root.querySelector('[data-scope="' + name + '"]'); }
  var message = root.querySelector(".scope-message"), row = find("row");
  var twoDimensions = root.dataset.y !== "";
  var show = twoDimensions ? "2d" : "x";       // or "y", for a projection
  var zoom = { x: null, y: null };             // the visible part of both axes
  var answer = null, shown = null, paused = false, timer = null, request = 0;

  var view = new PlotView(function () { // a new zoom on the curve
    if (view.zoom === zoom[show]) return;
    zoom[show] = view.zoom;
    load();
  });
  var main = new Plot(find("main"), view, { xLabel: "", yLabel: "Counts" });
  var heat = new Heatmap(find("heat"), { xLabel: root.dataset.x, yLabel: root.dataset.y, zoomed: function (x, y) {
    zoom.x = x;
    if (!row || !y) zoom.y = y;
    else zoom.y = [Math.floor(y[0]), Math.ceil(y[1])]; // whole detectors
    load();
  } });
  var fits = new Panel.Fits(root, {
    first: "gauss1",
    shown: function () { return shown; },
    zoom: function () { return view.zoom; },
    unit: function () { var unit = /\[(.*)\]/.exec(main.options.xLabel); return unit ? " " + unit[1] : ""; },
    resolution: /^energy/i.test(root.dataset.name),
    changed: function () { drawCurve(); }
  });

  // --- getting the counts ---

  function address() {
    var query = new URLSearchParams({ id: root.dataset.id });
    ["x", "y"].forEach(function (axis) {
      if (!zoom[axis]) return;
      query.set(axis + "from", zoom[axis][0]);
      query.set(axis + "to", zoom[axis][1]);
    });
    if (show === "2d") {
      query.set("xbins", 500);
      query.set("ybins", 300);
    } else {
      query.set("xbins", 4096);
      query.set("ybins", 4096);
      if (twoDimensions) query.set("project", show);
    }
    return "/histograms/data?" + query;
  }

  function say(text, isError) {
    message.textContent = text || "\u00a0";
    message.classList.toggle("error", Boolean(isError));
  }

  function load() {
    var mine = ++request;
    clearTimeout(timer);
    fetch(address()).then(function (response) { return response.json(); }).then(function (newest) {
      if (mine !== request) return; // something else was asked for in the meantime
      if (newest.error) { say(newest.error, true); return; }
      say("");
      answer = newest;
      draw();
    }).catch(function (error) {
      if (!(error instanceof TypeError)) console.error(error);
      if (mine === request) say("No contact with the web server.", true);
    }).then(function () { if (mine === request) timer = setTimeout(next, 2000); });
  }
  function next() {
    // Nothing new comes when no run is active. The status is updated by itself.
    var running = document.getElementById("online-status").dataset.running === "yes";
    if (document.hidden || paused || !running && !wasRunning) timer = setTimeout(next, 1000);
    else load();
    wasRunning = running; // once more at the end, for the last hits
  }
  var wasRunning = true;

  // --- drawing ---

  function draw() {
    find("heat").hidden = show !== "2d";
    find("main").hidden = find("fits").hidden = show === "2d";
    find("whole").disabled = !zoom.x && !(zoom.y && !(row && row.value !== ""));
    find("csv").disabled = find("picture").disabled = false;
    var send = root.querySelector(".to-logbook button");
    if (send) send.disabled = false;
    var visible = answer.counts.reduce(function (sum, n) { return sum + n; }, 0);
    function width(axis, together) {
      return Number(((axis.to - axis.from) / axis.bins).toPrecision(6)) + (together > 1 ? " (" + together + " together)" : "");
    }
    var items = [["Entries", String(answer.info.entries)], ["Visible counts", String(visible)]];
    if (show === "2d") {
      heat.show(answer);
      items.push(["Bin width, x", width(answer.x, answer.x_together)], ["Bin width, y", width(answer.y, answer.y_together)]);
    } else {
      var step = (answer.x.to - answer.x.from) / answer.x.bins;
      var x = answer.counts.map(function (_, i) { return answer.x.from + (i + 0.5) * step; });
      // The height of a fitted peak is only right for the bins it was made with.
      if (shown && shown.step !== step && fits.curves.length > 0) fits.clear();
      shown = { x: x, y: answer.counts, counts: true, step: step };
      main.options.xLabel = answer.x.title;
      if (visible > 0) {
        var mean = 0, squares = 0;
        answer.counts.forEach(function (n, i) { mean += n * x[i] / visible; });
        answer.counts.forEach(function (n, i) { squares += n * (x[i] - mean) * (x[i] - mean) / visible; });
        items.push(["Mean", Panel.number(mean)], ["Standard deviation", Panel.number(Math.sqrt(squares))]);
      }
      items.push(["Bin width", width(answer.x, answer.x_together)]);
      fits.enable();
      drawCurve();
    }
    Panel.facts(root.querySelector(".facts"), items);
    find(show === "2d" ? "heat" : "main").setAttribute("aria-label", "Plot of " + root.dataset.name + ": " + items.map(function (item) { return item.join(" "); }).join(", "));
  }
  function drawCurve() {
    if (!shown || show === "2d") return;
    main.log = find("log").checked;
    main.show({ series: [{ x: shown.x, y: shown.y, color: "--accent-fill", shape: "steps" }].concat(fits.curves) });
  }

  // --- controls ---

  function change(to) {
    show = to;
    root.querySelectorAll("[data-show]").forEach(function (button) {
      button.setAttribute("aria-pressed", String(button.dataset.show === show));
    });
    find("log").checked = show === "2d";
    shown = null;
    view.zoom = show === "2d" ? null : zoom[show];
    fits.clear();
    load();
  }
  root.querySelectorAll("[data-show]").forEach(function (button) {
    button.addEventListener("click", function () {
      if (row && row.value !== "" && button.dataset.show !== "x") { row.value = ""; zoom.y = null; }
      change(button.dataset.show);
    });
  });
  if (row) row.addEventListener("change", function () { // the spectrum of one detector
    zoom.y = row.value === "" ? null : [Number(row.value), Number(row.value) + 1];
    change(row.value === "" ? "2d" : "x");
  });
  find("whole").addEventListener("click", function () {
    zoom.x = null;
    if (!row || row.value === "") zoom.y = null;
    view.zoom = null;
    load();
  });
  find("pause").addEventListener("click", function () {
    paused = !paused;
    this.setAttribute("aria-pressed", String(paused));
    this.textContent = paused ? "Continue" : "Pause";
  });
  find("log").addEventListener("change", function () {
    heat.log = this.checked;
    if (show === "2d") heat.draw();
    else drawCurve();
  });
  Panel.redrawWithTheme(function () { heat.draw(); view.draw(); });

  // --- saving ---

  function fileName() { return root.dataset.name + (row && row.value !== "" ? "-" + row.value : ""); }
  find("csv").addEventListener("click", function () {
    if (show !== "2d") {
      Panel.download(Panel.table([main.options.xLabel || "x", "Counts"], [shown.x, shown.y]), fileName() + ".csv");
      return;
    }
    var columns = [[], [], []], a = answer; // only the bins with counts
    a.counts.forEach(function (n, i) {
      if (n === 0) return;
      columns[0].push(a.x.from + (i % a.x.bins + 0.5) * (a.x.to - a.x.from) / a.x.bins);
      columns[1].push(a.y.from + (Math.floor(i / a.x.bins) + 0.5) * (a.y.to - a.y.from) / a.y.bins);
      columns[2].push(n);
    });
    Panel.download(Panel.table([root.dataset.x || "x", root.dataset.y || "y", "Counts"], columns), fileName() + ".csv");
  });
  function picture(done) {
    view.cursor = heat.cursor = null;
    heat.draw();
    view.draw();
    Panel.picture([find("heat"), find("main")], done);
  }
  find("picture").addEventListener("click", function () {
    picture(function (blob) { Panel.download(blob, fileName() + ".png"); });
  });

  var form = root.querySelector(".to-logbook");
  if (form) form.addEventListener("submit", function (event) {
    event.preventDefault();
    var button = form.querySelector("button"), sent = find("sent");
    var body = new FormData(form);
    button.disabled = true;
    sent.textContent = "Sending …";
    body.set("id", root.dataset.id);
    if (row && row.value !== "") body.append("fit", root.dataset.y + " " + row.value);
    if (show !== "2d") fits.text().forEach(function (line) { body.append("fit", line); });
    picture(function (blob) {
      body.set("picture", blob, fileName() + ".png");
      fetch("/histograms/logbook", { method: "POST", body: body }).then(function (response) { return response.json(); }).then(function (result) {
        sent.textContent = result.error || result.text;
        if (!result.error) form.reset();
      }).catch(function () { sent.textContent = "No contact with the web server."; })
        .then(function () { button.disabled = false; });
    });
  });

  find("log").checked = twoDimensions;
  load();
})();
