// macglass start page settings. Edit freely, reload the page to see changes.
// (This file is plain JavaScript on purpose: a file:// page cannot read JSON.)
window.MG_CONFIG = {
  name: "David",
  locale: "en-GB",
  // LibreWolf spoofs the time zone to UTC (resistFingerprinting), so the page
  // always formats times in this zone explicitly.
  timeZone: "America/Asuncion",
  hour12: false,

  // Search. %s is the query. A typed address (example.com, https://...) opens directly.
  engine: "https://duckduckgo.com/?q=%s",
  // Type a prefix and a space to use another engine: "g linux" searches Google.
  shortcuts: {
    g: "https://www.google.com/search?q=%s",
    yt: "https://www.youtube.com/results?search_query=%s",
    gh: "https://github.com/search?q=%s",
    aur: "https://aur.archlinux.org/packages?K=%s",
    wiki: "https://en.wikipedia.org/w/index.php?search=%s",
  },

  // Weather comes from open-meteo.com (no key, no account). Set to null to turn it off.
  weather: { city: "Asuncion", lat: -25.2637, lon: -57.5759, unit: "celsius" },

  // Tiles under the search bar. "icon" is optional (default: first letter).
  links: [
    { name: "David Star", url: "https://david-star.com" },
    { name: "Photography", url: "https://photography.david-star.com" },
    { name: "Avantgarde", url: "https://avantgarde-inmo.com" },
    { name: "GitHub", url: "https://github.com" },
    { name: "Gmail", url: "https://mail.google.com" },
    { name: "Calendar", url: "https://calendar.google.com" },
    { name: "YouTube", url: "https://www.youtube.com" },
    { name: "Claude", url: "https://claude.ai" },
  ],
};
