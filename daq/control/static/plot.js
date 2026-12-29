// Draws curves on a canvas. Plots with the same view are zoomed together and
// share the cursor.
(function () {
  "use strict";

  // Round numbers for an axis, about `count` of them.
  function ticks(from, to, count) {
    var raw = (to - from) / count;
    var power = Math.pow(10, Math.floor(Math.log10(raw)));
    var step = [1, 2, 5, 10].map(function (n) { return n * power; }).find(function (s) { return s >= raw * 0.999; });
    var list = [];
    for (var i = Math.ceil(from / step - 1e-6); i * step <= to + step * 1e-6; ++i) list.push(i * step);
    return { list: list, digits: Math.min(9, Math.max(0, -Math.floor(Math.log10(step) + 1e-9))) };
  }

  // For x in seconds since 1970: marks at round times, in local time.
  function timeTicks(from, to, count) {
    var step = [1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 10800, 21600, 43200, 86400, 172800]
      .find(function (s) { return (to - from) / s <= count; }) || 604800;
    var shift = -60 * new Date(from * 1000).getTimezoneOffset(), list = [];
    for (var i = Math.ceil((from + shift) / step); i * step - shift <= to; ++i) list.push(i * step - shift);
    return { list: list, step: step };
  }
  function clock(seconds, step) {
    var date = new Date(seconds * 1000);
    function two(n) { return String(n).padStart(2, "0"); }
    var time = two(date.getHours()) + ":" + two(date.getMinutes());
    if (step < 60) return time + ":" + two(date.getSeconds());
    if (step >= 86400 || time === "00:00") return date.toLocaleDateString("en-GB", { day: "numeric", month: "short" });
    return time;
  }

  function text(value) {
    if (Number.isInteger(value)) return String(value);
    return Math.abs(value) >= 0.01 ? value.toFixed(2) : value.toPrecision(3);
  }

  // The view of one or more plots.
  function View(changed) {
    this.plots = [];
    this.zoom = null;    // [from, to], or null for everything
    this.cursor = null;  // in the unit of x
    this.drag = null;    // where the mouse button was pressed
    this.changed = changed || function () {};
  }
  View.prototype.draw = function () { this.plots.forEach(function (plot) { plot.draw(); }); };
  View.prototype.setZoom = function (zoom) {
    this.zoom = zoom;
    this.changed();
    this.draw();
  };

  // options: xLabel, yLabel, small (no labels on the axes), time (x is in seconds
  // since 1970), value (writes a y value)
  function Plot(canvas, view, options) {
    this.canvas = canvas;
    this.view = view;
    this.options = options;
    this.data = null; // {series: [{x, y, color, shape}], levels: [{y, label}], marks: [x], range: [from, to]}
    this.log = false;
    this.area = null; // the scales of the last drawing
    view.plots.push(this);
    if (!options.small) this.listen();
    new ResizeObserver(this.draw.bind(this)).observe(canvas);
  }

  // shape is "line", "steps" (a histogram) or "dots". The first series is the
  // one that the cursor follows, and that decides the range of x.
  Plot.prototype.show = function (data) { this.data = data; this.draw(); };

  // The first and last point to draw, with one on each side of the zoomed part.
  Plot.prototype.visible = function (x) {
    var first = 0, last = x.length - 1, zoom = this.view.zoom;
    if (zoom) {
      while (first < last && x[first + 1] < zoom[0]) ++first;
      while (last > first && x[last - 1] > zoom[1]) --last;
    }
    return [first, last];
  };

  Plot.prototype.draw = function () {
    var canvas = this.canvas, width = canvas.clientWidth, height = canvas.clientHeight;
    if (width === 0) return; // hidden
    var ratio = window.devicePixelRatio || 1;
    canvas.width = Math.round(width * ratio);
    canvas.height = Math.round(height * ratio);
    this.area = null;
    var data = this.data;
    if (!data || data.series.length === 0 || data.series[0].x.length === 0) return;
    var self = this, view = this.view, small = this.options.small, log = this.log;
    var c = canvas.getContext("2d");
    c.scale(ratio, ratio);
    var style = getComputedStyle(document.documentElement);
    function color(name) { return style.getPropertyValue(name).trim(); }
    c.font = "12px " + color("--font");

    // The range of y, from what is visible.
    var low = Infinity, high = -Infinity;
    data.series.forEach(function (series) {
      var range = self.visible(series.x);
      for (var i = range[0]; i <= range[1]; ++i) {
        var y = series.y[i];
        if (y < low) low = y;
        if (y > high) high = y;
      }
    });
    if (!(low <= high)) { low = 0; high = 1; } // nothing but NaN
    if (data.range) {
      low = data.range[0];
      high = data.range[1];
    } else {
      (data.levels || []).forEach(function (level) { // only if it does not make the curve tiny
        if (level.y < high + 2 * (high - low)) high = Math.max(high, level.y);
      });
      var counts = data.series[0].shape === "steps";
      var margin = Math.max((high - low) * 0.06, counts ? 0.1 : 1);
      low = counts && low >= 0 ? 0 : low - margin;
      high += margin;
    }
    if (log) {
      low = Math.max(low, data.series[0].shape === "steps" ? 0.5 : 1);
      high = Math.max(high * 1.2, low * 10);
    }
    var x = data.series[0].x;
    var from = view.zoom ? view.zoom[0] : x[0], to = view.zoom ? view.zoom[1] : x[x.length - 1];
    if (!(to > from)) to = from + 1;
    var left = small ? 2 : 72, right = width - (small ? 2 : 12), top = small ? 4 : 22, bottom = height - (small ? 4 : 28);
    function px(value) { return left + (value - from) / (to - from) * (right - left); }
    var scale = log ? Math.log(high / low) : high - low;
    function py(value) {
      var part = log ? Math.log(Math.max(value, low * 0.5) / low) / scale : (value - low) / scale;
      return bottom - part * (bottom - top);
    }
    this.area = { left: left, right: right, from: from, to: to };

    // Axes.
    if (!small) {
      c.strokeStyle = color("--border");
      c.fillStyle = color("--text-muted");
      c.lineWidth = 1;
      c.textBaseline = "middle";
      c.textAlign = "right";
      var axis = ticks(low, high, Math.max(3, Math.floor((bottom - top) / 40)));
      if (log) {
        axis = { list: [], digits: 0 };
        for (var decade = Math.ceil(Math.log10(low)); Math.pow(10, decade) <= high; ++decade)
          axis.list.push(Math.pow(10, decade));
      }
      axis.list.forEach(function (value) {
        var y = Math.round(py(value)) + 0.5;
        c.beginPath(); c.moveTo(left, y); c.lineTo(right, y); c.stroke();
        c.fillText(value.toFixed(axis.digits), left - 8, y);
      });
      c.textBaseline = "top";
      c.textAlign = "center";
      var wanted = Math.max(2, Math.floor((right - left) / (this.options.time ? 70 : 110))), time = this.options.time;
      axis = time ? timeTicks(from, to, wanted) : ticks(from, to, wanted);
      var free = right - c.measureText(this.options.xLabel).width - 8; // the unit is there
      axis.list.forEach(function (value) {
        var label = time ? clock(value, axis.step) : value.toFixed(axis.digits);
        if (px(value) + c.measureText(label).width / 2 < free) c.fillText(label, px(value), bottom + 8);
      });
      c.textAlign = "right";
      c.fillText(this.options.xLabel, right, bottom + 8);
      c.textAlign = "left";
      c.fillText(this.options.yLabel, 4, 2);
    }

    c.save();
    c.beginPath(); c.rect(left, top - 4, right - left, bottom - top + 8); c.clip();
    c.lineWidth = 1;
    (data.marks || []).forEach(function (mark) {
      c.strokeStyle = color("--text-muted");
      c.setLineDash([2, 3]);
      c.beginPath(); c.moveTo(px(mark), top); c.lineTo(px(mark), bottom); c.stroke();
    });
    (data.levels || []).forEach(function (level) {
      if (level.y > high || level.y < low) return;
      c.strokeStyle = color("--text-muted");
      c.setLineDash([6, 4]);
      c.beginPath(); c.moveTo(left, py(level.y)); c.lineTo(right, py(level.y)); c.stroke();
      c.fillStyle = color("--text-muted");
      c.textAlign = "right";
      c.textBaseline = "bottom";
      c.fillText(level.label, right - 6, py(level.y) - 3);
    });
    c.setLineDash([]);
    c.lineJoin = "round";
    data.series.forEach(function (series) {
      var range = self.visible(series.x), i;
      c.strokeStyle = c.fillStyle = color(series.color);
      c.lineWidth = series.width || 1.5;
      if (series.shape === "dots") {
        for (i = range[0]; i <= range[1]; ++i) c.fillRect(px(series.x[i]) - 1, py(series.y[i]) - 1, 2, 2);
        return;
      }
      c.beginPath();
      var gap = true, half = series.shape === "steps" && series.x.length > 1 ? (series.x[1] - series.x[0]) / 2 : 0;
      for (i = range[0]; i <= range[1]; ++i) {
        var y = series.y[i];
        if (Number.isNaN(y)) { gap = true; continue; } // no run, or the start of a filter
        if (gap) c.moveTo(px(series.x[i] - half), py(y));
        gap = false;
        if (half) c.lineTo(px(series.x[i] - half), py(y));
        c.lineTo(px(series.x[i] + half), py(y));
      }
      c.stroke();
    });
    if (view.drag !== null && view.cursor !== null) {
      c.globalAlpha = 0.15;
      c.fillStyle = color("--text");
      c.fillRect(px(Math.min(view.cursor, view.drag)), top, Math.abs(px(view.cursor) - px(view.drag)), bottom - top);
      c.globalAlpha = 1;
    } else if (view.cursor !== null && !small) {
      this.drawCursor(c, color, px, py, top, bottom, right);
    }
    c.restore();
  };

  Plot.prototype.drawCursor = function (c, color, px, py, top, bottom, right) {
    var first = this.data.series[0], range = this.visible(first.x), nearest = range[0], cursor = this.view.cursor;
    for (var i = range[0]; i <= range[1]; ++i)
      if (Math.abs(first.x[i] - cursor) < Math.abs(first.x[nearest] - cursor)) nearest = i;
    var options = this.options, written = options.value || text;
    var x = first.x[nearest], at = px(x), parts = [options.time ? new Date(x * 1000).toLocaleString("en-GB", { day: "numeric", month: "short", hour: "2-digit", minute: "2-digit", second: "2-digit" }) : text(x) + " " + options.xLabel];
    c.strokeStyle = color("--text-muted");
    c.lineWidth = 1;
    c.beginPath(); c.moveTo(at, top); c.lineTo(at, bottom); c.stroke();
    this.data.series.forEach(function (series) {
      if (series.x !== first.x || Number.isNaN(series.y[nearest])) return;
      parts.push((series.name ? series.name + " " : "") + written(series.y[nearest]));
      c.fillStyle = color(series.color);
      c.strokeStyle = color("--surface");
      c.lineWidth = 2;
      c.beginPath(); c.arc(at, py(series.y[nearest]), 5, 0, 2 * Math.PI); c.fill(); c.stroke();
    });
    var label = parts.join("   "), size = c.measureText(label).width + 16;
    var box = at + 10 + size > right ? at - 10 - size : at + 10;
    c.fillStyle = color("--surface-2");
    c.fillRect(box, top + 2, size, 24);
    c.fillStyle = color("--text");
    c.textAlign = "left";
    c.textBaseline = "middle";
    c.fillText(label, box + 8, top + 14);
  };

  // Mouse and touch: drag to zoom, move to read values.
  Plot.prototype.listen = function () {
    var self = this, view = this.view, canvas = this.canvas;
    function position(event) {
      var area = self.area, x = event.clientX - canvas.getBoundingClientRect().left;
      x = Math.min(Math.max(x, area.left), area.right);
      return area.from + (x - area.left) / (area.right - area.left) * (area.to - area.from);
    }
    canvas.addEventListener("pointermove", function (event) {
      if (!self.area) return;
      view.cursor = position(event);
      view.draw();
    });
    canvas.addEventListener("pointerdown", function (event) {
      if (!self.area || event.button !== 0) return;
      canvas.setPointerCapture(event.pointerId);
      view.drag = view.cursor = position(event);
    });
    canvas.addEventListener("pointerup", function (event) {
      if (view.drag === null || !self.area) return;
      var a = view.drag, b = position(event);
      view.drag = null;
      if (Math.abs(a - b) > (self.area.to - self.area.from) * 0.005) view.setZoom([Math.min(a, b), Math.max(a, b)]);
      else view.draw();
    });
    canvas.addEventListener("pointercancel", function () { view.drag = view.cursor = null; view.draw(); });
    canvas.addEventListener("pointerleave", function () {
      if (view.drag === null) { view.cursor = null; view.draw(); }
    });
    canvas.addEventListener("dblclick", function () { view.setZoom(null); });
  };

  window.PlotView = View;
  window.PlotTicks = ticks;
  window.Plot = Plot;
})();
