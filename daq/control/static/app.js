// Small helpers for the pages; htmx does the rest. All code is in this file, so
// that the Content-Security-Policy can forbid scripts in the pages.
(function () {
  "use strict";

  function applyTheme(theme) {
    if (theme === "light" || theme === "dark") document.documentElement.dataset.theme = theme;
    else delete document.documentElement.dataset.theme;
  }
  try { applyTheme(localStorage.getItem("ocldaq-theme")); } catch (e) { /* storage blocked */ }

  document.addEventListener("click", function (event) {
    var button = event.target.closest("[data-action]");
    if (!button) return;
    if (button.dataset.action === "toggle-nav") document.body.classList.toggle("nav-open");
    if (button.dataset.action === "toggle-theme") {
      var dark = document.documentElement.dataset.theme
        ? document.documentElement.dataset.theme === "dark"
        : window.matchMedia("(prefers-color-scheme: dark)").matches;
      var next = dark ? "light" : "dark";
      applyTheme(next);
      try { localStorage.setItem("ocldaq-theme", next); } catch (e) { /* ignore */ }
    }
  });

  // --- settings: mark what is changed, and fill a column from the "All" row ---
  function mark(input) {
    if (!input.name) return;
    var changed;
    if (input.type === "checkbox") {
      changed = input.checked !== input.defaultChecked;
      input.closest("td, label").classList.toggle("changed", changed);
    } else {
      changed = input.tagName === "SELECT"
        ? !input.options[input.selectedIndex].defaultSelected
        : input.value.replace(",", ".") !== input.defaultValue;
      input.classList.toggle("changed", changed);
    }
  }
  function countChanges(form) {
    var n = form.querySelectorAll("input.changed, select.changed, td.changed, label.changed").length;
    form.querySelector("[data-changes]").textContent =
      n === 0 ? "No changes" : n === 1 ? "1 change" : n + " changes";
  }
  function edited(event) {
    var input = event.target;
    var form = input.closest && input.closest("form.settings");
    if (!form || input.closest(".apply")) return;
    if (input.dataset.fill) {
      form.querySelectorAll('[data-column="' + input.dataset.fill + '"]').forEach(function (cell) {
        if (cell.type === "checkbox") cell.checked = input.checked;
        else if (input.value !== "") cell.value = input.value;
        mark(cell);
      });
    } else {
      mark(input);
    }
    countChanges(form);
  }
  document.addEventListener("input", edited);
  document.addEventListener("reset", function (event) {
    setTimeout(function () { // the values are reset after this event
      event.target.querySelectorAll("input, select").forEach(mark);
      countChanges(event.target);
    });
  });
  document.addEventListener("DOMContentLoaded", function () {
    document.querySelectorAll("form.settings").forEach(countChanges);
  });

  // --- say so when the numbers on the page are no longer updated ---
  function stale(yes) { document.getElementById("stale").hidden = !yes; }
  document.addEventListener("htmx:sendError", function () { stale(true); });
  document.addEventListener("htmx:timeout", function () { stale(true); });
  document.addEventListener("htmx:afterOnLoad", function () { stale(false); });
})();
