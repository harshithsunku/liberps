// SPDX-FileCopyrightText: 2026 harshithsunku and liberps contributors
// SPDX-License-Identifier: Apache-2.0
// The liberps documentation: colours, copy buttons, the section one reads, the search, and the ring on the home page.
// Everything on the site can be read without this file.
(function () {
  "use strict";
  var root = document.documentElement;
  var each = function (selector, fn) { Array.prototype.forEach.call(document.querySelectorAll(selector), fn); };
  var remember = function (key, value) { try { localStorage.setItem(key, value); } catch (e) { /* not allowed: forget it */ } };
  var make = function (tag, classes, text) {
    var el = document.createElement(tag);
    if (classes) el.className = classes;
    if (text) el.textContent = text;
    return el;
  };

  // ---- light and dark ----
  each(".theme", function (button) {
    button.hidden = false;
    button.addEventListener("click", function () {
      var now = root.getAttribute("data-theme") ||
        (window.matchMedia("(prefers-color-scheme: dark)").matches ? "dark" : "light");
      var next = now === "dark" ? "light" : "dark";
      root.setAttribute("data-theme", next);
      remember("liberps-theme", next);
    });
  });

  // ---- drawings that move can be stopped, all at once ----
  var motion = [];
  var tellMotion = function () {
    motion.forEach(function (b) { b.textContent = root.classList.contains("still") ? "Play" : "Pause"; });
  };
  each(".fig", function (figure) {
    if (!figure.querySelector(".d-frames")) return;
    var button = make("button", "motion");
    button.type = "button";
    button.addEventListener("click", function () {
      remember("liberps-motion", root.classList.toggle("still") ? "off" : "on");
      tellMotion();
    });
    motion.push(button);
    figure.appendChild(button);
  });
  tellMotion();

  // ---- copy ----
  each("pre.code", function (pre) {
    var box = make("div", "codebox");
    pre.parentNode.insertBefore(box, pre);
    box.appendChild(pre);
    if (!navigator.clipboard) return;
    var button = make("button", "copy", "Copy");
    button.type = "button";
    button.addEventListener("click", function () {
      navigator.clipboard.writeText(pre.getAttribute("data-copy") || pre.textContent).then(function () {
        button.textContent = "Copied";
        button.classList.add("done");
        setTimeout(function () { button.textContent = "Copy"; button.classList.remove("done"); }, 1600);
      });
    });
    box.appendChild(button);
  });

  // ---- what is wider than the screen can be scrolled with the keyboard ----
  var reachable = function () {
    each("pre.code, .tw, .fig", function (el) {
      if (el.scrollWidth > el.clientWidth + 1) {
        el.tabIndex = 0;
        el.setAttribute("role", "group");
        el.setAttribute("aria-label", el.matches("pre") ? "Code" : el.matches(".fig") ? "Drawing" : "Table");
      } else if (el.tabIndex === 0) {
        el.removeAttribute("tabindex");
        el.removeAttribute("role");
        el.removeAttribute("aria-label");
      }
    });
  };
  reachable();
  window.addEventListener("resize", reachable);

  // ---- the menu of small screens closes when one goes elsewhere ----
  each(".menu", function (menu) {
    document.addEventListener("click", function (e) { if (!menu.contains(e.target)) menu.open = false; });
    document.addEventListener("keydown", function (e) {
      if (e.key === "Escape" && menu.open) { menu.open = false; menu.querySelector("summary").focus(); }
    });
  });
  each(".toc a", function (a) { a.addEventListener("click", function () { document.querySelector(".toc").open = false; }); });

  // ---- the section one reads ----
  var links = document.querySelectorAll(".onpage a");
  if (links.length) {
    var heads = Array.prototype.map.call(links, function (a) { return document.getElementById(a.hash.slice(1)); });
    var waiting = false;
    var mark = function () {
      waiting = false;
      var current = 0;
      for (var i = 0; i < heads.length; i++) if (heads[i].getBoundingClientRect().top < 130) current = i;
      if (window.innerHeight + window.scrollY >= document.body.scrollHeight - 4) {
        for (i = heads.length - 1; i > current; i--)
          if (heads[i].getBoundingClientRect().top < window.innerHeight * 0.7) { current = i; break; }
      }
      for (i = 0; i < links.length; i++) {
        if (i === current) links[i].setAttribute("aria-current", "true"); else links[i].removeAttribute("aria-current");
      }
    };
    window.addEventListener("scroll", function () {
      if (!waiting) { waiting = true; requestAnimationFrame(mark); }
    }, { passive: true });
    mark();
  }

  // ---- search: the index is loaded when somebody searches for the first time ----
  var opener = document.querySelector(".search-open");
  if (opener && window.HTMLDialogElement) {
    opener.hidden = false;
    var dialog = null, input, list, hint;
    var MOST = 20;
    var words = function () { return input.value.toLowerCase().split(/\s+/).filter(Boolean); };

    var highlighted = function (text, terms) {
      var part = document.createDocumentFragment();
      var low = text.toLowerCase(), at = 0;
      while (at < text.length) {
        var next = -1, length = 0;
        terms.forEach(function (t) {
          var i = low.indexOf(t, at);
          if (i >= 0 && (next < 0 || i < next || (i === next && t.length > length))) { next = i; length = t.length; }
        });
        if (next < 0) break;
        part.appendChild(document.createTextNode(text.slice(at, next)));
        part.appendChild(make("mark", "", text.slice(next, next + length)));
        at = next + length;
      }
      part.appendChild(document.createTextNode(text.slice(at)));
      return part;
    };

    var find = function (terms) {
      var found = [];
      (window.liberpsIndex || []).forEach(function (entry) {
        var page = entry[1].toLowerCase(), title = entry[2].toLowerCase(), text = entry[3].toLowerCase(), score = 0;
        for (var i = 0; i < terms.length; i++) {
          var t = terms[i], inTitle = title.indexOf(t), inText = text.indexOf(t);
          if (inTitle < 0 && inText < 0 && page.indexOf(t) < 0) return;
          score += (inTitle >= 0 ? 12 : 0) + (inTitle === 0 ? 4 : 0) + (page.indexOf(t) >= 0 ? 5 : 0) +
            (inText >= 0 ? 1 + Math.min(text.split(t).length - 2, 6) * 0.5 : 0);
        }
        var phrase = terms.join(" ");
        if (terms.length > 1 && (title.indexOf(phrase) >= 0 || text.indexOf(phrase) >= 0)) score += 8;
        found.push([score, entry]);
      });
      return found.sort(function (a, b) { return b[0] - a[0]; }).slice(0, MOST);
    };

    var show = function () {
      var terms = words();
      list.textContent = "";
      input.classList.remove("first");
      if (!terms.length) { hint.textContent = "For example: set_port_state, flush, trap, continuity-check, Pending"; return; }
      if (!window.liberpsIndex) { hint.textContent = "Loading ..."; return; }
      var found = find(terms);
      hint.textContent = !found.length ? "Nothing found. Try fewer words, or a part of one." :
        found.length === 1 ? "1 place" : found.length + (found.length === MOST ? " best places" : " places");
      input.classList.toggle("first", found.length > 0);
      found.forEach(function (f) {
        var entry = f[1], item = make("li"), a = make("a"), title = make("b"), text = make("span");
        var at = Math.max(0, Math.min.apply(null, terms.map(function (t) {
          var k = entry[3].toLowerCase().indexOf(t);
          return k < 0 ? Infinity : k;
        }).concat(entry[3].length)) - 50);
        if (at >= entry[3].length) at = 0;
        a.href = entry[0] || "./";
        title.appendChild(highlighted(entry[1] + (entry[2] ? " \u203a " + entry[2] : ""), terms));
        text.appendChild(highlighted((at ? "\u2026" : "") + entry[3].slice(at, at + 170) +
          (entry[3].length > at + 170 ? "\u2026" : ""), terms));
        a.appendChild(title);
        a.appendChild(text);
        a.addEventListener("click", function () { dialog.close(); });
        item.appendChild(a);
        list.appendChild(item);
      });
    };

    var open = function () {
      if (!dialog) {
        dialog = make("dialog", "search");
        dialog.setAttribute("aria-label", "Search the documentation");
        input = make("input");
        input.type = "search";
        input.placeholder = "Search the documentation";
        input.autocomplete = "off";
        input.spellcheck = false;
        input.setAttribute("aria-label", "Search the documentation");
        list = make("ul");
        hint = make("p");
        hint.setAttribute("role", "status");
        dialog.appendChild(input);
        dialog.appendChild(hint);
        dialog.appendChild(list);
        document.body.appendChild(dialog);
        input.addEventListener("input", show);
        // Enter takes the first place; the arrow keys go through the list and back to the field.
        dialog.addEventListener("keydown", function (e) {
          var places = Array.prototype.slice.call(list.querySelectorAll("a"));
          var at = places.indexOf(document.activeElement);
          if (e.key === "Enter" && at < 0 && places.length) { e.preventDefault(); places[0].click(); }
          if (e.key !== "ArrowDown" && e.key !== "ArrowUp") return;
          e.preventDefault();
          at += e.key === "ArrowDown" ? (at < 0 ? 2 : 1) : -1;
          (at < 0 || !places.length ? input : places[Math.min(at, places.length - 1)]).focus();
        });
        dialog.addEventListener("click", function (e) { if (e.target === dialog) dialog.close(); });
        var script = make("script");
        script.src = document.querySelector("script[data-index]").getAttribute("data-index");
        script.addEventListener("load", show);
        script.addEventListener("error", function () { hint.textContent = "The index could not be loaded."; });
        document.body.appendChild(script);
      }
      dialog.showModal();
      input.select();
      show();
    };
    opener.addEventListener("click", open);
    document.addEventListener("keydown", function (e) {
      if (dialog && dialog.open) return;
      var typing = /^(INPUT|TEXTAREA|SELECT)$/.test(e.target.tagName) || e.target.isContentEditable;
      if ((e.key === "/" && !typing && !e.ctrlKey && !e.metaKey && !e.altKey) ||
          (e.key.toLowerCase() === "k" && (e.ctrlKey || e.metaKey))) { e.preventDefault(); open(); }
    });
  }

  // ---- the ring on the home page ----
  var ring = document.getElementById("ring");
  if (ring) {
    var buttons = document.querySelectorAll(".steps button");
    var step = function (name) {
      ring.setAttribute("data-step", name);
      each(".told > p", function (p) { p.classList.toggle("now", p.getAttribute("data-step") === name); });
      Array.prototype.forEach.call(buttons, function (b) {
        b.setAttribute("aria-pressed", String(b.getAttribute("data-step") === name));
      });
    };
    each(".steps", function (el) { el.hidden = false; });
    Array.prototype.forEach.call(buttons, function (b) {
      b.addEventListener("click", function () { step(b.getAttribute("data-step")); });
    });
    step("idle");
  }
})();
