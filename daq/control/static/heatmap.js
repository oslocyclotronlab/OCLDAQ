// Draws a histogram with two dimensions on a canvas. Few counts are close to
// the background, and many stand out. Bins without counts are not drawn.
(function () {
  "use strict";

  // 256 colors between the --heat-1 ... --heat-5 of the style sheet.
  function colors(style) {
    var stops = [1, 2, 3, 4, 5].map(function (i) {
      var hex = style.getPropertyValue("--heat-" + i).trim();
      return [1, 3, 5].map(function (at) { return parseInt(hex.slice(at, at + 2), 16); });
    });
    var table = [];
    for (var i = 0; i < 256; ++i) {
      var place = i / 255 * 4, low = Math.min(3, Math.floor(place)), part = place - low;
      table.push(stops[low].map(function (value, c) { return Math.round(value + part * (stops[low + 1][c] - value)); }));
    }
    return table;
  }

  // options: xLabel, yLabel, zoomed(x, y) with ranges [from, to]
  function Heatmap(canvas, options) {
    this.canvas = canvas;
    this.options = options;
    this.data = null; // {x: {from, to, bins}, y: ..., counts}
    this.log = true;
    this.area = null;
    this.cursor = this.drag = null; // positions in CSS pixels
    this.listen();
    new ResizeObserver(this.draw.bind(this)).observe(canvas);
  }
  Heatmap.prototype.show = function (data) {
    this.data = data;
    var highest = 0;
    data.counts.forEach(function (n) { if (n > highest) highest = n; });
    this.highest = highest;
    this.draw();
  };

  // 0 to 1; one count is always visible
  Heatmap.prototype.strength = function (count) {
    if (this.highest <= 1) return 1;
    return this.log ? Math.log(count) / Math.log(this.highest) : (count - 1) / (this.highest - 1);
  };

  Heatmap.prototype.draw = function () {
    var canvas = this.canvas, width = canvas.clientWidth, height = canvas.clientHeight, data = this.data;
    if (width === 0) return; // hidden
    var ratio = window.devicePixelRatio || 1;
    canvas.width = Math.round(width * ratio);
    canvas.height = Math.round(height * ratio);
    this.area = null;
    if (!data) return;
    var c = canvas.getContext("2d");
    c.scale(ratio, ratio);
    var style = getComputedStyle(document.documentElement);
    function color(name) { return style.getPropertyValue(name).trim(); }
    var table = colors(style), self = this;
    var a = this.area = { left: 72, right: width - 84, top: 22, bottom: height - 28 };
    var nx = data.x.bins, ny = data.y.bins;

    var small = document.createElement("canvas");
    small.width = nx;
    small.height = ny;
    var image = small.getContext("2d").createImageData(nx, ny);
    data.counts.forEach(function (count, i) {
      if (count <= 0) return;
      var rgb = table[Math.max(0, Math.min(255, Math.round(self.strength(count) * 255)))];
      var at = 4 * ((ny - 1 - Math.floor(i / nx)) * nx + i % nx); // y goes up
      image.data[at] = rgb[0]; image.data[at + 1] = rgb[1]; image.data[at + 2] = rgb[2]; image.data[at + 3] = 255;
    });
    small.getContext("2d").putImageData(image, 0, 0);
    c.imageSmoothingEnabled = false;
    c.drawImage(small, a.left, a.top, a.right - a.left, a.bottom - a.top);

    c.font = "12px " + color("--font");
    c.strokeStyle = color("--border");
    c.lineWidth = 1;
    c.strokeRect(a.left + 0.5, a.top + 0.5, a.right - a.left, a.bottom - a.top);
    c.fillStyle = color("--text-muted");
    function px(value) { return a.left + (value - data.x.from) / (data.x.to - data.x.from) * (a.right - a.left); }
    function py(value) { return a.bottom - (value - data.y.from) / (data.y.to - data.y.from) * (a.bottom - a.top); }
    var axis = PlotTicks(data.x.from, data.x.to, Math.max(2, Math.floor((a.right - a.left) / 110)));
    c.textAlign = "center";
    c.textBaseline = "top";
    var free = a.right - c.measureText(this.options.xLabel).width - 8; // the unit is there
    axis.list.forEach(function (value) {
      var label = value.toFixed(axis.digits);
      if (px(value) + c.measureText(label).width / 2 < free) c.fillText(label, px(value), a.bottom + 8);
    });
    c.textAlign = "right";
    c.fillText(this.options.xLabel, a.right, a.bottom + 8);
    axis = PlotTicks(data.y.from, data.y.to, Math.max(2, Math.floor((a.bottom - a.top) / 40)));
    c.textBaseline = "middle";
    axis.list.forEach(function (value) { c.fillText(value.toFixed(axis.digits), a.left - 8, py(value)); });
    c.textAlign = "left";
    c.textBaseline = "top";
    c.fillText(this.options.yLabel, 4, 2);

    // The scale of the colors.
    if (this.highest > 0) {
      c.fillText("Counts", a.right + 16, 2);
      for (var i = 0; i < 256; ++i) {
        c.fillStyle = "rgb(" + table[i].join(",") + ")";
        var top = a.bottom - (i + 1) / 256 * (a.bottom - a.top);
        c.fillRect(a.right + 16, top, 12, (a.bottom - a.top) / 256 + 0.6);
      }
      c.fillStyle = color("--text-muted");
      c.textBaseline = "middle";
      var marks = [1, this.highest];
      if (this.log) for (var n = 10; n < this.highest / 2; n *= 10) marks.push(n);
      else if (this.highest > 4) marks.push(Math.round((1 + this.highest) / 2));
      if (this.highest === 1) marks = [1];
      marks.forEach(function (count) {
        c.fillText(count >= 1e5 ? count.toExponential(1) : String(count), a.right + 32, a.bottom - self.strength(count) * (a.bottom - a.top));
      });
    }

    if (!this.cursor) return;
    if (this.drag) {
      c.globalAlpha = 0.2;
      c.fillStyle = color("--text");
      c.fillRect(Math.min(this.drag[0], this.cursor[0]), Math.min(this.drag[1], this.cursor[1]),
        Math.abs(this.drag[0] - this.cursor[0]), Math.abs(this.drag[1] - this.cursor[1]));
      c.globalAlpha = 1;
      return;
    }
    var at = this.position(this.cursor), column = Math.min(nx - 1, Math.floor(at.partX * nx)), row = Math.min(ny - 1, Math.floor(at.partY * ny));
    function range(axis, bin) {
      var step = (axis.to - axis.from) / axis.bins, from = axis.from + bin * step;
      var text = String(Number(from.toPrecision(7)));
      return step === 1 ? text : text + " – " + Number((from + step).toPrecision(7));
    }
    var label = "x " + range(data.x, column) + "   y " + range(data.y, row) + "   counts " + data.counts[row * nx + column];
    var size = c.measureText(label).width + 16, x = this.cursor[0] + 12, y = Math.max(a.top + 2, this.cursor[1] - 30);
    if (x + size > a.right) x = Math.max(a.left, this.cursor[0] - 12 - size);
    c.fillStyle = color("--surface-2");
    c.fillRect(x, y, size, 24);
    c.fillStyle = color("--text");
    c.textAlign = "left";
    c.textBaseline = "middle";
    c.fillText(label, x + 8, y + 12);
  };

  // From pixels to the axes.
  Heatmap.prototype.position = function (point) {
    var a = this.area, d = this.data;
    var partX = (point[0] - a.left) / (a.right - a.left), partY = (a.bottom - point[1]) / (a.bottom - a.top);
    return { partX: partX, partY: partY, x: d.x.from + partX * (d.x.to - d.x.from), y: d.y.from + partY * (d.y.to - d.y.from) };
  };

  Heatmap.prototype.listen = function () {
    var self = this, canvas = this.canvas;
    function point(event) {
      var box = canvas.getBoundingClientRect(), a = self.area;
      return [Math.min(Math.max(event.clientX - box.left, a.left), a.right), Math.min(Math.max(event.clientY - box.top, a.top), a.bottom)];
    }
    canvas.addEventListener("pointermove", function (event) {
      if (!self.area) return;
      self.cursor = point(event);
      self.draw();
    });
    canvas.addEventListener("pointerdown", function (event) {
      if (!self.area || event.button !== 0) return;
      canvas.setPointerCapture(event.pointerId);
      self.drag = self.cursor = point(event);
    });
    canvas.addEventListener("pointerup", function (event) {
      if (!self.drag || !self.area) return;
      var from = self.position(self.drag), end = point(event), to = self.position(end);
      var wide = Math.abs(end[0] - self.drag[0]) > 5, high = Math.abs(end[1] - self.drag[1]) > 5, d = self.data;
      self.drag = null;
      // Only across or only up: zoom on that axis alone.
      if (wide || high) self.options.zoomed(wide ? [Math.min(from.x, to.x), Math.max(from.x, to.x)] : [d.x.from, d.x.to],
        high ? [Math.min(from.y, to.y), Math.max(from.y, to.y)] : [d.y.from, d.y.to]);
      else self.draw();
    });
    canvas.addEventListener("pointercancel", function () { self.drag = self.cursor = null; self.draw(); });
    canvas.addEventListener("pointerleave", function () { if (!self.drag) { self.cursor = null; self.draw(); } });
    canvas.addEventListener("dblclick", function () { self.options.zoomed(null, null); });
  };

  window.Heatmap = Heatmap;
})();
