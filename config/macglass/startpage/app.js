/* macglass start page logic. No dependencies, no network except open-meteo (weather). */
(function () {
  "use strict";

  var DEFAULTS = {
    name: "", locale: "en-GB", timeZone: "UTC", hour12: false,
    engine: "https://duckduckgo.com/?q=%s", shortcuts: {}, weather: null, links: [],
  };
  var C = Object.assign({}, DEFAULTS, window.MG_CONFIG || {});
  var TZ = C.timeZone;

  function $(id) { return document.getElementById(id); }
  function el(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) { e.className = cls; }
    if (text !== undefined) { e.textContent = text; }
    return e;
  }

  // ---------------------------------------------------------------- time
  // Everything is formatted in the configured zone, never in the browser's
  // (LibreWolf reports UTC because of resistFingerprinting).
  function fmt(opts, ms) {
    var o = Object.assign({ timeZone: TZ }, opts);
    return new Intl.DateTimeFormat(C.locale, o).format(new Date(ms));
  }

  function parts(ms) {
    var out = {};
    new Intl.DateTimeFormat("en-US", {
      timeZone: TZ, hourCycle: "h23", year: "numeric", month: "numeric", day: "numeric",
      hour: "numeric", minute: "numeric",
    }).formatToParts(new Date(ms)).forEach(function (p) {
      if (p.type !== "literal") { out[p.type] = parseInt(p.value, 10); }
    });
    return out;
  }

  function dayKey(p) { return p.year * 10000 + p.month * 100 + p.day; }
  function keyOf(ms) { return dayKey(parts(ms)); }

  function keyAddDays(key, n) {
    var y = Math.floor(key / 10000), m = Math.floor(key / 100) % 100, d = key % 100;
    var t = new Date(Date.UTC(y, m - 1, d + n));
    return t.getUTCFullYear() * 10000 + (t.getUTCMonth() + 1) * 100 + t.getUTCDate();
  }

  function isoWeek(p) {
    var t = new Date(Date.UTC(p.year, p.month - 1, p.day));
    var dow = (t.getUTCDay() + 6) % 7;            // Monday = 0
    t.setUTCDate(t.getUTCDate() - dow + 3);       // Thursday of this week
    var first = new Date(Date.UTC(t.getUTCFullYear(), 0, 4));
    return 1 + Math.round(((t - first) / 86400000 - 3 + ((first.getUTCDay() + 6) % 7)) / 7);
  }

  function hhmm(ms) { return fmt({ hour: "2-digit", minute: "2-digit", hour12: !!C.hour12 }, ms); }

  // --------------------------------------------------------------- header
  function greeting(h) {
    var g = h < 5 ? "Good night" : h < 12 ? "Good morning" : h < 18 ? "Good afternoon" : "Good evening";
    return C.name ? g + ", " + C.name : g;
  }

  function tick() {
    var now = Date.now(), p = parts(now);
    var t = hhmm(now), clock = $("clock");
    var m = /^(.*?)([:.])(.*)$/.exec(t);
    clock.textContent = "";
    if (m) {
      clock.appendChild(document.createTextNode(m[1]));
      clock.appendChild(el("span", "colon", m[2]));
      clock.appendChild(document.createTextNode(m[3]));
    } else {
      clock.textContent = t;
    }
    var date = $("date");
    date.textContent = "";
    date.appendChild(el("span", "", fmt({ weekday: "long", day: "numeric", month: "long" }, now)));
    date.appendChild(el("span", "wk", "Week " + isoWeek(p)));
    $("greeting").textContent = greeting(p.hour);
    document.title = "Start";
    return dayKey(p);
  }

  // ---------------------------------------------------------------- search
  function looksLikeAddress(s) {
    if (/^[a-z][a-z0-9+.-]*:\/\//i.test(s) || /^(about|file|view-source):/i.test(s)) { return true; }
    return /^[^\s/]+\.[a-z]{2,}(:\d+)?([/?#]\S*)?$/i.test(s) || /^localhost(:\d+)?([/?#]\S*)?$/i.test(s);
  }

  function go(text) {
    var s = text.trim();
    if (!s) { return; }
    var url;
    var sp = s.indexOf(" ");
    var key = sp > 0 ? s.slice(0, sp).toLowerCase() : "";
    if (key && Object.prototype.hasOwnProperty.call(C.shortcuts, key)) {
      url = C.shortcuts[key].replace("%s", encodeURIComponent(s.slice(sp + 1).trim()));
    } else if (looksLikeAddress(s)) {
      if (/^(localhost|\d{1,3}(\.\d{1,3}){3})(:\d+)?([/?#]|$)/i.test(s)) { url = "http://" + s; }
      else if (/^[a-z][a-z0-9+.-]*:/i.test(s)) { url = s; }
      else { url = "https://" + s; }
    } else {
      url = C.engine.replace("%s", encodeURIComponent(s));
    }
    window.location.href = url;
  }

  function initSearch() {
    var q = $("q");
    $("search").addEventListener("submit", function (e) { e.preventDefault(); go(q.value); });
    document.addEventListener("keydown", function (e) {
      if (e.key === "/" && document.activeElement !== q && !e.ctrlKey && !e.metaKey && !e.altKey) {
        e.preventDefault();
        q.focus();
      } else if (e.key === "Escape") {
        q.value = "";
        q.focus();
      }
    });
    q.focus();
  }

  // ----------------------------------------------------------------- links
  var TINTS = ["--mg-blue", "--mg-accent", "--mg-orange", "--mg-pink", "--mg-violet", "--mg-teal", "--mg-yellow", "--mg-mint"];

  function initLinks() {
    var nav = $("links");
    C.links.forEach(function (l, i) {
      var a = el("a", "link");
      a.href = l.url;
      a.title = l.url;
      var ic = el("div", "ic", l.icon || (l.name || "?").charAt(0).toUpperCase());
      ic.style.setProperty("--c", "var(" + TINTS[i % TINTS.length] + ")");
      a.appendChild(ic);
      a.appendChild(el("span", "t", l.name));
      nav.appendChild(a);
    });
  }

  // ---------------------------------------------------------------- agenda
  function eventDays(ev) {
    // Returns [firstDayKey, lastDayKey] in the configured zone.
    if (ev.ad) { return [ev.d0, ev.d1]; }
    return [keyOf(ev.s * 1000), keyOf(Math.max(ev.s, ev.e - 1) * 1000)];
  }

  function evRow(ev, now) {
    var row = el("div", "ev");
    row.style.setProperty("--c", ev.c || "var(--mg-accent)");
    row.appendChild(el("div", "bar"));
    var tx = el("div", "tx");
    tx.appendChild(el("div", "ti", ev.t || "(no title)"));
    var when;
    if (ev.ad) { when = "All day"; }
    else { when = hhmm(ev.s * 1000) + " - " + hhmm(ev.e * 1000); }
    if (!ev.ad) {
      if (ev.e * 1000 < now) { row.classList.add("past"); }
      else if (ev.s * 1000 <= now) { row.classList.add("now"); when = "Now, until " + hhmm(ev.e * 1000); }
    }
    var sub = ev.l ? when + "  -  " + ev.l : when;
    tx.appendChild(el("div", "su", sub));
    row.appendChild(tx);
    return row;
  }

  function renderAgenda(today) {
    var box = $("agenda");
    box.textContent = "";
    var data = window.MG_EVENTS;
    var h2 = el("h2", "", "Today");
    box.appendChild(h2);

    if (!data || !Array.isArray(data.events)) {
      box.appendChild(el("div", "empty", "No calendar data yet. Open the calendar (click the clock in the bar) once to sync."));
      return;
    }
    var now = Date.now();
    h2.appendChild(el("span", "r", "synced " + hhmm(data.updated * 1000)));

    function forDay(key) {
      return data.events.filter(function (ev) {
        var d = eventDays(ev);
        return d[0] <= key && key <= d[1];
      }).sort(function (a, b) { return (b.ad ? 1 : 0) - (a.ad ? 1 : 0) || a.s - b.s; });
    }
    var MAX = 5;
    var list = forDay(today);
    if (list.length === 0) {
      box.appendChild(el("div", "empty", "Nothing planned today."));
    }
    list.slice(0, MAX).forEach(function (ev) { box.appendChild(evRow(ev, now)); });
    if (list.length > MAX) { box.appendChild(el("div", "more", "+" + (list.length - MAX) + " more today")); }

    var next = forDay(keyAddDays(today, 1));
    if (next.length) {
      box.appendChild(el("h3", "", "Tomorrow"));
      next.slice(0, 3).forEach(function (ev) { box.appendChild(evRow(ev, 0)); });
      if (next.length > 3) { box.appendChild(el("div", "more", "+" + (next.length - 3) + " more")); }
    }
  }

  // --------------------------------------------------------------- weather
  var NS = "http://www.w3.org/2000/svg";
  var GLYPH = {
    sun: '<circle cx="12" cy="12" r="4.2"/><path d="M12 3v2M12 19v2M3 12h2M19 12h2M5.6 5.6l1.4 1.4M17 17l1.4 1.4M5.6 18.4L7 17M17 7l1.4-1.4"/>',
    moon: '<path d="M20 14.5A8 8 0 019.5 4 8 8 0 1020 14.5z"/>',
    cloud: '<path d="M7 18h10a4 4 0 00.6-7.95A5.5 5.5 0 007 9.2 4.4 4.4 0 007 18z"/>',
    part: '<circle cx="8.5" cy="8.5" r="3"/><path d="M8.5 2.5v1.2M2.5 8.5h1.2M4.3 4.3l.9.9M12.7 4.3l-.9.9"/><path d="M9 19h8.5a3.5 3.5 0 00.4-6.97A4.8 4.8 0 009.4 11.6 3.7 3.7 0 009 19z"/>',
    rain: '<path d="M7 15h10a4 4 0 00.6-7.95A5.5 5.5 0 007 6.2 4.4 4.4 0 007 15z"/><path d="M8 18l-1 2.5M12 18l-1 2.5M16 18l-1 2.5"/>',
    snow: '<path d="M7 15h10a4 4 0 00.6-7.95A5.5 5.5 0 007 6.2 4.4 4.4 0 007 15z"/><path d="M8 18.5h.01M12 19.5h.01M16 18.5h.01M10 21h.01M14 21h.01"/>',
    storm: '<path d="M7 14h10a4 4 0 00.6-7.95A5.5 5.5 0 007 5.2 4.4 4.4 0 007 14z"/><path d="M12.5 14l-2.2 3.6h3l-2 3.4"/>',
    fog: '<path d="M4 9h16M6 13h12M4 17h16"/>',
  };

  function wmo(code, day) {
    if (code === 0) { return day ? ["sun", "Clear"] : ["moon", "Clear"]; }
    if (code === 1) { return day ? ["sun", "Mostly clear"] : ["moon", "Mostly clear"]; }
    if (code === 2) { return ["part", "Partly cloudy"]; }
    if (code === 3) { return ["cloud", "Overcast"]; }
    if (code === 45 || code === 48) { return ["fog", "Fog"]; }
    if (code >= 51 && code <= 57) { return ["rain", "Drizzle"]; }
    if ((code >= 61 && code <= 67) || (code >= 80 && code <= 82)) { return ["rain", code >= 80 ? "Showers" : "Rain"]; }
    if ((code >= 71 && code <= 77) || code === 85 || code === 86) { return ["snow", "Snow"]; }
    if (code >= 95) { return ["storm", "Thunderstorm"]; }
    return ["cloud", "Cloudy"];
  }

  function svg(name) {
    var s = document.createElementNS(NS, "svg");
    s.setAttribute("viewBox", "0 0 24 24");
    s.setAttribute("aria-hidden", "true");
    s.innerHTML = GLYPH[name] || GLYPH.cloud;
    return s;
  }

  function renderWeather(w, cfg, stale) {
    var box = $("weather");
    box.hidden = false;
    box.textContent = "";
    var h2 = el("h2", "", cfg.city || "Weather");
    if (stale) { h2.appendChild(el("span", "r", "offline, last known")); }
    box.appendChild(h2);

    var cur = w.current, unit = cfg.unit === "fahrenheit" ? "F" : "C";
    var info = wmo(cur.weather_code, cur.is_day === 1);
    var now = el("div", "w-now");
    now.appendChild(svg(info[0]));
    var mid = el("div");
    mid.appendChild(el("div", "w-temp", Math.round(cur.temperature_2m) + "°"));
    now.appendChild(mid);
    var side = el("div");
    side.appendChild(el("div", "w-desc", info[1]));
    side.appendChild(el("div", "w-sub", "Feels like " + Math.round(cur.apparent_temperature) + "°" + unit +
      "  -  H " + Math.round(w.daily.temperature_2m_max[0]) + "° L " + Math.round(w.daily.temperature_2m_min[0]) + "°"));
    now.appendChild(side);
    box.appendChild(now);

    var days = el("div", "w-days");
    for (var i = 1; i < w.daily.time.length && i <= 5; i++) {
      var d = el("div", "w-day");
      var ms = Date.parse(w.daily.time[i] + "T12:00:00Z");
      d.appendChild(el("span", "", new Intl.DateTimeFormat(C.locale, { timeZone: "UTC", weekday: "short" }).format(new Date(ms))));
      d.appendChild(svg(wmo(w.daily.weather_code[i], true)[0]));
      var b = el("b", "", Math.round(w.daily.temperature_2m_max[i]) + "°");
      d.appendChild(b);
      d.appendChild(document.createTextNode(Math.round(w.daily.temperature_2m_min[i]) + "°"));
      days.appendChild(d);
    }
    box.appendChild(days);
  }

  function loadWeather() {
    var cfg = C.weather;
    if (!cfg) { return; }
    var cacheKey = "mg-weather-" + cfg.lat + "," + cfg.lon;
    var cached = null;
    try { cached = JSON.parse(localStorage.getItem(cacheKey) || "null"); } catch (e) { cached = null; }
    var fresh = cached && Date.now() - cached.at < 15 * 60 * 1000;
    if (cached) { renderWeather(cached.data, cfg, !fresh && !navigator.onLine); }
    if (fresh) { return; }

    var url = "https://api.open-meteo.com/v1/forecast?latitude=" + cfg.lat + "&longitude=" + cfg.lon +
      "&current=temperature_2m,apparent_temperature,weather_code,is_day" +
      "&daily=weather_code,temperature_2m_max,temperature_2m_min&forecast_days=6" +
      "&timezone=" + encodeURIComponent(TZ) +
      "&temperature_unit=" + (cfg.unit === "fahrenheit" ? "fahrenheit" : "celsius");
    fetch(url).then(function (r) {
      if (!r.ok) { throw new Error("weather " + r.status); }
      return r.json();
    }).then(function (data) {
      try { localStorage.setItem(cacheKey, JSON.stringify({ at: Date.now(), data: data })); } catch (e) { /* private mode */ }
      renderWeather(data, cfg, false);
    }).catch(function () {
      if (cached) { renderWeather(cached.data, cfg, true); }
    });
  }

  // ------------------------------------------------------------------ main
  var lastDay = tick();
  initSearch();
  initLinks();
  renderAgenda(lastDay);
  loadWeather();
  setInterval(function () {
    var d = tick();
    if (d !== lastDay) { lastDay = d; }
    renderAgenda(d);   // cheap, keeps past/now states current
  }, 30000);
  setInterval(tick, 1000);
})();
