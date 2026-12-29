// The page with count rates (templates/rates.html): one plot per detector type,
// detector or module. All have the same time axis.
(function () {
  "use strict";
  var root = document.getElementById("rates");
  if (!root) return;
  var list = root.querySelector(".rate-plots"), message = root.querySelector(".scope-message");
  var whole = root.querySelector('[data-scope="whole"]'), same = root.querySelector('[data-scope="same"]');
  var isData = root.dataset.show === "data", isOverview = root.dataset.show === "";
  var query = new URLSearchParams({ show: root.dataset.show, time: root.dataset.time, rate: root.dataset.rate });
  var plots = {}, answer = null; // plots by name
  var view = new PlotView(function () { whole.disabled = !view.zoom; if (answer) draw(); });

  function written(value) {
    if (isData) return value.toFixed(2) + "\u202fMB/s";
    return (value < 100 ? value.toFixed(1) : Math.round(value).toLocaleString("en").replaceAll(",", "\u202f")) + "/s";
  }

  function newPlot(series) {
    var box = document.createElement("div"), head = document.createElement("h3");
    var name = document.createElement(isOverview ? "a" : "span"), now = document.createElement("span");
    name.textContent = series.name;
    if (isOverview) name.href = "/rates?" + new URLSearchParams({ show: series.name, time: root.dataset.time, rate: root.dataset.rate });
    else name.title = series.channels.join(", ");
    var silent = document.createElement("span");
    now.className = "now";
    silent.className = "badge danger";
    silent.hidden = true;
    head.append(name, silent, now);
    var canvas = document.createElement("canvas");
    canvas.setAttribute("role", "img");
    box.append(head, canvas);
    list.append(box);
    return { box: box, now: now, silent: silent, canvas: canvas, plot: new Plot(canvas, view, { xLabel: "", yLabel: "", time: true, value: written }) };
  }

  function highest(series) {
    var top = 0;
    series.values.forEach(function (y, i) {
      var x = answer.times[i];
      if (y > top && (!view.zoom || (x >= view.zoom[0] && x <= view.zoom[1]))) top = y;
    });
    return top;
  }

  function draw() {
    var tops = answer.series.map(highest), common = Math.max.apply(null, tops.concat(0));
    answer.series.forEach(function (series, i) {
      var own = plots[series.name] = plots[series.name] || newPlot(series);
      var top = same.checked ? common : tops[i];
      own.now.textContent = series.newest === null ? "" : written(series.newest);
      own.silent.textContent = isOverview ? series.silent + " without counts" : "no counts";
      own.silent.hidden = series.silent === 0;
      own.canvas.setAttribute("aria-label", series.name + ": highest " + written(tops[i]) + (series.newest === null ? "" : ", now " + written(series.newest)));
      own.plot.show({
        series: [{ x: answer.times, y: series.values, color: "--accent-fill", shape: "line", width: 1.5 }],
        marks: answer.runs.map(function (run) { return run.from; }), range: [0, top * 1.1 || 1]
      });
    });
    var names = answer.series.map(function (series) { return series.name; });
    Object.keys(plots).forEach(function (name) {
      if (names.includes(name)) return;
      view.plots.splice(view.plots.indexOf(plots[name].plot), 1);
      plots[name].box.remove();
      delete plots[name];
    });
  }

  function load() {
    if (document.hidden && answer) { setTimeout(load, 1000); return; }
    fetch("/rates/data?" + query).then(function (response) { return response.json(); }).then(function (newest) {
      newest.series.forEach(function (series) {
        series.values = series.values.map(function (y) { return y === null ? NaN : isData ? y / 1e6 : y; });
        if (isData && series.newest !== null) series.newest /= 1e6;
      });
      answer = newest;
      message.textContent = newest.series.length > 0 ? "\u00a0" : "There was no run in this time.";
      message.classList.remove("error");
      if (view.drag === null) draw(); // not while the mouse chooses a part
    }).catch(function (error) {
      if (!(error instanceof TypeError)) console.error(error);
      message.textContent = "No contact with the web server.";
      message.classList.add("error");
    }).then(function () { setTimeout(load, 2000); });
  }

  whole.addEventListener("click", function () { view.setZoom(null); });
  same.addEventListener("change", function () { if (answer) draw(); });
  Panel.redrawWithTheme(function () { view.draw(); });
  load();
})();
