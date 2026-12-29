// The calculations of the scope: the filters of the modules, and fits. Nothing
// here touches the page, so that it can be tested: see analysis_test.js.
//
// All times are in the unit of `step`, the time between two samples.
(function (exports) {
  "use strict";

  // --- filters ---

  // sums[i] is the sum of the first i samples.
  function runningSums(trace) {
    var sums = new Float64Array(trace.length + 1);
    for (var i = 0; i < trace.length; ++i) sums[i + 1] = sums[i] + trace[i];
    return sums;
  }

  // The number of samples closest to a time.
  function samples(time, step, minimum) { return Math.max(minimum, Math.round(time / step)); }

  // The trigger filter: the average of the newest `rise` minus the average of an
  // equally long part before the gap. In ADC units, like the trigger threshold.
  // NaN at the start, where the filter is not full yet.
  function triggerFilter(trace, step, rise, gap) {
    var L = samples(rise, step, 1), G = samples(gap, step, 0);
    var sums = runningSums(trace), result = new Float64Array(trace.length).fill(NaN);
    for (var end = 2 * L + G; end <= trace.length; ++end) {
      var leading = sums[end] - sums[end - L];
      var trailing = sums[end - L - G] - sums[end - 2 * L - G];
      result[end - 1] = (leading - trailing) / L;
    }
    return result;
  }

  // The CFD: the trigger filter times 1 - scale/8, minus the filter `delay` ago.
  // The pulse is where it crosses zero after the maximum.
  function cfd(filter, step, delay, scale) {
    var D = samples(delay, step, 1), weight = 1 - scale / 8;
    var result = new Float64Array(filter.length).fill(NaN);
    for (var i = D; i < filter.length; ++i) result[i] = weight * filter[i] - filter[i - D];
    return result;
  }

  function average(values, from, to) {
    var sum = 0;
    for (var i = from; i < to; ++i) sum += values[i];
    return sum / (to - from);
  }

  // The energy filter, for pulses that decay with the time `tau`: see H. Tan et
  // al., IEEE Trans. Nucl. Sci. 51 (2004) 1541. The three sums are combined so
  // that the decay cancels, and scaled to give the height of the pulse in ADC
  // units. A flat top shows that tau is right.
  function energyFilter(trace, step, rise, gap, tau) {
    var L = samples(rise, step, 1), G = samples(gap, step, 0);
    var decay = Math.exp(-step / Math.max(tau, step / 100)); // from one sample to the next
    var decayL = Math.pow(decay, L);
    var result = new Float64Array(trace.length).fill(NaN);
    if (trace.length < 2 * L + G) return result;
    // There can be a pulse at one of the ends, but rarely at both.
    var n = Math.min(10, trace.length);
    var baseline = Math.min(average(trace, 0, n), average(trace, trace.length - n, trace.length));
    var sums = runningSums(trace);
    for (var end = 2 * L + G; end <= trace.length; ++end) {
      var leading = sums[end] - sums[end - L] - L * baseline;
      var middle = sums[end - L] - sums[end - L - G] - G * baseline;
      var trailing = sums[end - L - G] - sums[end - 2 * L - G] - L * baseline;
      result[end - 1] = (1 - decay) * (middle + (leading - decayL * trailing) / (1 - decayL));
    }
    return result;
  }

  // Where the trigger filter goes above the threshold, as sample numbers.
  function triggers(filter, threshold) {
    var list = [], above = false;
    for (var i = 0; i < filter.length; ++i) {
      if (filter[i] >= threshold && !above) list.push(i);
      above = filter[i] >= threshold;
    }
    return list;
  }

  // Everything together. `p` has the parameters with their names in the module.
  function analyze(trace, step, p) {
    var trigger = triggerFilter(trace, step, p.TRIGGER_RISETIME, p.TRIGGER_FLATTOP);
    var energy = energyFilter(trace, step, p.ENERGY_RISETIME, p.ENERGY_FLATTOP, p.TAU);
    var found = p.TRIGGER_THRESHOLD > 0 ? triggers(trigger, p.TRIGGER_THRESHOLD) : [];
    // The energy is read in the middle of the flat top.
    var wait = samples(p.ENERGY_RISETIME, step, 1) + Math.floor(samples(p.ENERGY_FLATTOP, step, 0) / 2);
    var warnings = [];
    if (2 * p.TRIGGER_RISETIME + p.TRIGGER_FLATTOP < 4 * step)
      warnings.push("The trigger filter is so short compared to the time between samples that it is not shown correctly.");
    if (2 * p.ENERGY_RISETIME + p.ENERGY_FLATTOP > trace.length * step)
      warnings.push("The trace is too short for the energy filter.");
    else if (2 * p.ENERGY_RISETIME + p.ENERGY_FLATTOP < 4 * step)
      warnings.push("The energy filter is so short compared to the time between samples that it is not shown correctly.");
    return {
      trigger: trigger,
      cfd: cfd(trigger, step, p.CFDDelay, p.CFDScale),
      energy: energy,
      triggers: found,
      heights: found.map(function (i) { return i + wait < energy.length ? energy[i + wait] : NaN; }),
      warnings: warnings
    };
  }

  // --- fits ---

  function gauss(x, p, slope) {
    var d = (x - p[1]) / p[2], shape = Math.exp(-d * d / 2);
    slope[0] = shape;
    slope[1] = p[0] * shape * d / p[2];
    slope[2] = p[0] * shape * d * d / p[2];
    return p[0] * shape;
  }

  // The level at both ends of the data, from the outer tenth.
  function ends(y) {
    var n = Math.max(1, Math.floor(y.length / 10));
    return [average(y, 0, n), average(y, y.length - n, y.length)];
  }

  // Start values for a peak on a straight line.
  function guessPeak(x, y, withBackground) {
    var level = withBackground ? ends(y) : [0, 0], n = y.length;
    var width = Math.max(1, Math.floor(n / 50)), best = 0, height = -Infinity, area = 0;
    function above(i) { return y[i] - level[0] - (level[1] - level[0]) * i / Math.max(1, n - 1); }
    for (var i = 0; i < n; ++i) {
      var sum = 0, count = 0;
      for (var j = Math.max(0, i - width); j <= Math.min(n - 1, i + width); ++j) { sum += above(j); ++count; }
      if (sum / count > height) { height = sum / count; best = i; }
      area += above(i);
    }
    var bin = (x[n - 1] - x[0]) / Math.max(1, n - 1);
    var sigma = Math.abs(area * bin / (height * Math.sqrt(2 * Math.PI)));
    sigma = Math.min(Math.max(sigma || 0, bin), (x[n - 1] - x[0]) / 2);
    return [height, x[best], sigma, (level[0] + level[1]) / 2, (level[1] - level[0]) / (x[n - 1] - x[0])];
  }

  // value(x, p, slope, x0) gives the function, and puts its derivatives in
  // `slope`. x0 is the first x for the decay, and otherwise the middle.
  var functions = {
    exponential: {
      title: "Exponential decay",
      formula: "A · exp(−(x − x₀) / τ) + C, where x₀ is the start of the range",
      names: ["A", "τ", "C"],
      origin: function (x) { return x[0]; },
      guess: function (x, y) {
        var level = ends(y), height = level[0] - level[1], i = 0;
        while (i < y.length - 1 && (y[i] - level[1]) / height > Math.exp(-1)) ++i;
        return [height || 1, Math.max(x[i] - x[0], x[1] - x[0]), level[1]];
      },
      value: function (x, p, slope, x0) {
        var shape = Math.exp(-(x - x0) / p[1]);
        slope[0] = shape;
        slope[1] = p[0] * shape * (x - x0) / (p[1] * p[1]);
        slope[2] = 1;
        return p[0] * shape + p[2];
      }
    },
    gauss: {
      title: "Gaussian",
      formula: "A · exp(−(x − μ)² / 2σ²)",
      names: ["A", "μ", "σ"],
      guess: function (x, y) { return guessPeak(x, y, false).slice(0, 3); },
      value: gauss
    },
    gauss1: {
      title: "Gaussian + straight line",
      formula: "A · exp(−(x − μ)² / 2σ²) + a + b (x − x₀), where x₀ is the middle of the range",
      names: ["A", "μ", "σ", "a", "b"],
      guess: function (x, y) { return guessPeak(x, y, true); },
      value: function (x, p, slope, x0) {
        slope[3] = 1;
        slope[4] = x - x0;
        return gauss(x, p, slope) + p[3] + p[4] * (x - x0);
      }
    },
    gauss2: {
      title: "Gaussian + parabola",
      formula: "A · exp(−(x − μ)² / 2σ²) + a + b (x − x₀) + c (x − x₀)², where x₀ is the middle of the range",
      names: ["A", "μ", "σ", "a", "b", "c"],
      guess: function (x, y) { return guessPeak(x, y, true).concat(0); },
      value: function (x, p, slope, x0) {
        var d = x - x0;
        slope[3] = 1;
        slope[4] = d;
        slope[5] = d * d;
        return gauss(x, p, slope) + p[3] + p[4] * d + p[5] * d * d;
      }
    }
  };

  // The inverse of a symmetric matrix, or null. It is scaled first, because the
  // parameters can have very different sizes.
  function invert(matrix) {
    var n = matrix.length, i, j, k;
    var scale = matrix.map(function (row, r) { return Math.sqrt(row[r]); });
    if (scale.some(function (s) { return !(s > 0) || !isFinite(s); })) return null;
    var a = matrix.map(function (row, r) {
      return row.map(function (v, c) { return v / scale[r] / scale[c]; })
        .concat(row.map(function (_, c) { return r === c ? 1 : 0; }));
    });
    for (i = 0; i < n; ++i) {
      var pivot = i;
      for (j = i + 1; j < n; ++j) if (Math.abs(a[j][i]) > Math.abs(a[pivot][i])) pivot = j;
      if (Math.abs(a[pivot][i]) < 1e-13) return null;
      var row = a[i]; a[i] = a[pivot]; a[pivot] = row;
      for (k = 2 * n - 1; k >= i; --k) a[i][k] /= a[i][i];
      for (j = 0; j < n; ++j) {
        if (j === i) continue;
        for (k = 2 * n - 1; k >= i; --k) a[j][k] -= a[j][i] * a[i][k];
      }
    }
    return a.map(function (r, m) { return r.slice(n).map(function (v, c) { return v / scale[m] / scale[c]; }); });
  }

  // Fits one of the functions to the data with the Levenberg-Marquardt method.
  //
  // options.counts: the data are counts, so use the Poisson likelihood. This is
  //                 also right for bins with few or no counts.
  // options.start:  start values; those that are not numbers are guessed.
  //
  // Gives {values, errors, names, chi2, freedom, at(x)}. Throws an Error with an
  // explanation if there is no result.
  function fit(name, x, y, options) {
    var f = functions[name], n = f.names.length;
    if (x.length <= n) throw new Error("There are too few points in the range.");
    if (y.every(function (value) { return value === y[0]; })) throw new Error("The values in the range are all the same.");
    var counts = Boolean(options && options.counts);
    var x0 = f.origin ? f.origin(x) : (x[0] + x[x.length - 1]) / 2;
    var p = f.guess(x, y).map(function (value, i) {
      var own = options && options.start ? options.start[i] : NaN;
      return Number.isFinite(own) ? own : value;
    });
    var slope = new Array(n);

    // How bad the fit is, and what is needed for the next step.
    function evaluate(q) {
      var result = { cost: 0, gradient: new Array(n).fill(0), matrix: [] };
      for (var r = 0; r < n; ++r) result.matrix.push(new Array(n).fill(0));
      for (var i = 0; i < x.length; ++i) {
        var value = f.value(x[i], q, slope, x0), weight = 1;
        if (counts) {
          value = Math.max(value, 1e-6);
          weight = 1 / value;
          result.cost += 2 * (value - y[i] + (y[i] > 0 ? y[i] * Math.log(y[i] / value) : 0));
        } else {
          result.cost += (y[i] - value) * (y[i] - value);
        }
        for (r = 0; r < n; ++r) {
          result.gradient[r] += weight * slope[r] * (y[i] - value);
          for (var c = 0; c <= r; ++c) result.matrix[r][c] += weight * slope[r] * slope[c];
        }
      }
      for (r = 0; r < n; ++r) for (c = 0; c < r; ++c) result.matrix[c][r] = result.matrix[r][c];
      return result;
    }

    var now = evaluate(p), damping = 1e-3, done = false;
    for (var step = 0; step < 300 && !done; ++step) {
      var inverse = invert(now.matrix.map(function (row, r) {
        return row.map(function (v, c) { return r === c ? v * (1 + damping) : v; });
      }));
      if (!inverse) break;
      var next = p.map(function (value, r) {
        return value + inverse[r].reduce(function (sum, v, c) { return sum + v * now.gradient[c]; }, 0);
      });
      var trial = evaluate(next);
      if (Number.isFinite(trial.cost) && trial.cost <= now.cost) {
        done = now.cost - trial.cost <= 1e-10 * (now.cost + 1e-30);
        p = next;
        now = trial;
        damping = Math.max(damping / 10, 1e-12);
      } else {
        damping *= 10;
        done = damping > 1e12; // no direction is better: this is the minimum
      }
    }
    var covariance = invert(now.matrix);
    if (!done || !covariance || !p.every(Number.isFinite))
      throw new Error("The fit did not work. Choose another range or start values.");
    var freedom = x.length - n;
    // The noise of a trace is not known, so take it from the fit itself.
    var variance = counts ? 1 : now.cost / freedom;
    if (name !== "exponential") p[2] = Math.abs(p[2]);
    return {
      name: name,
      names: f.names,
      values: p,
      errors: covariance.map(function (row, r) { return Math.sqrt(row[r] * variance); }),
      chi2: counts ? now.cost : null,
      freedom: freedom,
      at: function (position) { return f.value(position, p, new Array(n), x0); }
    };
  }

  // Counts values in bins of `width`. Gives the middle of every bin as x.
  function histogram(values, width) {
    var low = Infinity, high = -Infinity, i;
    for (i = 0; i < values.length; ++i) {
      low = Math.min(low, values[i]);
      high = Math.max(high, values[i]);
    }
    var first = Math.floor(low / width), n = Math.min(Math.floor(high / width) - first + 1, 100000);
    var x = [], y = new Array(n).fill(0);
    for (i = 0; i < n; ++i) x.push((first + i + 0.5) * width);
    for (i = 0; i < values.length; ++i) {
      var bin = Math.floor(values[i] / width) - first;
      if (bin < n) ++y[bin];
    }
    return { x: x, y: y };
  }

  exports.triggerFilter = triggerFilter;
  exports.cfd = cfd;
  exports.energyFilter = energyFilter;
  exports.analyze = analyze;
  exports.functions = functions;
  exports.fit = fit;
  exports.histogram = histogram;
})(typeof module === "object" ? module.exports : (window.Analysis = {}));
