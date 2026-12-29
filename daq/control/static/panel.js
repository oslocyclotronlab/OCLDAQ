// What the scope and the histogram page share: fits (templates/parts.html), and
// saving of plots and tables.
(function () {
  "use strict";

  function times(n, step) { return Array.from({ length: n }, function (_, i) { return i * step; }); }
  function number(value) { return Number.isInteger(value) ? String(value) : value.toFixed(2); }
  function errorText(value, error) { // two digits of the error
    var digits = Math.min(12, Math.max(0, 1 - Math.floor(Math.log10(error))));
    return Number.isFinite(digits) ? value.toFixed(digits) + " ± " + error.toFixed(digits) : String(value);
  }

  // options:
  //   first       the function that is chosen at the start
  //   shown()     {x, y, counts} of the plot
  //   zoom()      the visible part [from, to], or null
  //   unit()      written after a time or energy, e.g. " µs"
  //   resolution  true if the position of a peak is an energy
  //   changed()   the curves are others: draw again
  //   fitted(name, result), cleared()  optional
  function Fits(root, options) {
    var self = this, panel = root.querySelector(".fit");
    function find(name) { return panel.querySelector('[data-scope="' + name + '"]'); }
    var chooser = panel.querySelector("select"), starts = panel.querySelector(".starts");
    var results = panel.querySelector(".results"), message = panel.querySelector(".fit-message");
    this.curves = [];

    function chosen() { return Analysis.functions[chooser.value]; }
    function showFunction() {
      panel.querySelector(".formula").textContent = chosen().formula;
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
    function field(name) {
      var text = panel.querySelector('[name="' + name + '"]').value.trim().replace(",", ".");
      return text === "" ? NaN : Number(text);
    }
    function fit() {
      message.textContent = "";
      // What is typed goes before what is visible.
      var from = field("from"), to = field("to"), zoom = options.zoom(), shown = options.shown();
      if (Number.isNaN(from)) from = zoom ? zoom[0] : -Infinity;
      if (Number.isNaN(to)) to = zoom ? zoom[1] : Infinity;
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
      self.curves.push({ x: curve, y: curve.map(result.at), color: "--text", shape: "line", width: 2 });
      var line = document.createElement("li"), unit = options.unit();
      var parts = result.names.map(function (name, i) {
        return name + " = " + errorText(result.values[i], result.errors[i]) + ("τμσ".includes(name) ? unit : "");
      });
      if (chooser.value !== "exponential") {
        parts.push("FWHM = " + errorText(2.3548 * result.values[2], 2.3548 * result.errors[2]) + unit);
        if (options.resolution) parts.push("resolution " + (235.48 * result.values[2] / result.values[1]).toFixed(2) + " %");
        if (shown.counts) { // the area in counts, from the height and the width of a bin
          var area = result.values[0] * result.values[2] * Math.sqrt(2 * Math.PI) / (x[1] - x[0]);
          parts.push("area " + area.toFixed(0) + " counts");
        }
      }
      if (result.chi2 !== null) parts.push("χ²/ndf = " + result.chi2.toFixed(1) + "/" + result.freedom);
      line.textContent = chosen().title + " from " + number(x[0]) + " to " + number(x[x.length - 1]) + ": " + parts.join(", ");
      results.append(line);
      find("clear").disabled = false;
      if (options.fitted) options.fitted(chooser.value, result);
      options.changed();
    }
    this.clear = function () {
      self.curves = [];
      results.replaceChildren();
      message.textContent = "";
      find("clear").disabled = true;
      if (options.cleared) options.cleared();
      options.changed();
    };
    this.enable = function () { find("fit").disabled = false; };
    this.text = function () {
      return Array.from(results.children).map(function (line) { return line.textContent; });
    };
    chooser.value = options.first;
    showFunction();
    chooser.addEventListener("change", showFunction);
    find("fit").addEventListener("click", fit);
    find("clear").addEventListener("click", self.clear);
  }

  function download(blob, name) {
    var link = document.createElement("a");
    link.href = URL.createObjectURL(blob);
    link.download = name;
    link.click();
    setTimeout(function () { URL.revokeObjectURL(link.href); }, 1000);
  }

  // One column of numbers per name.
  function table(names, columns) {
    var lines = [names.join(",")];
    columns[0].forEach(function (_, i) {
      lines.push(columns.map(function (column) {
        return Number.isNaN(column[i]) ? "" : String(Number(column[i].toFixed(6)));
      }).join(","));
    });
    return new Blob([lines.join("\n") + "\n"], { type: "text/csv" });
  }

  // Calls done(blob) with one PNG of all canvases that are visible.
  function picture(canvases, done) {
    var parts = canvases.filter(function (c) { return c.clientWidth > 0; });
    var all = document.createElement("canvas");
    all.width = parts[0].width;
    all.height = parts.reduce(function (sum, c) { return sum + c.height; }, 0);
    var c = all.getContext("2d"), y = 0;
    c.fillStyle = getComputedStyle(document.documentElement).getPropertyValue("--surface");
    c.fillRect(0, 0, all.width, all.height);
    parts.forEach(function (part) { c.drawImage(part, 0, y); y += part.height; });
    all.toBlob(done);
  }

  function redrawWithTheme(draw) {
    new MutationObserver(draw).observe(document.documentElement, { attributeFilter: ["data-theme"] });
    window.matchMedia("(prefers-color-scheme: dark)").addEventListener("change", draw);
  }

  // Shows [name, value] pairs in a <dl>.
  function facts(list, items) {
    list.replaceChildren();
    items.forEach(function (item) {
      var row = document.createElement("div");
      var name = document.createElement("dt"), value = document.createElement("dd");
      name.textContent = item[0];
      value.textContent = item[1];
      row.append(name, value);
      list.append(row);
    });
  }

  window.Panel = { Fits: Fits, download: download, table: table, picture: picture, redrawWithTheme: redrawWithTheme, facts: facts, times: times, number: number };
})();
