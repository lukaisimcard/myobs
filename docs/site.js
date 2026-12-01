// myobs page: latest release downloads (GitHub API, one request, cached), OS highlight, screenshot lightbox.
(function () {
  var REPO = 'lukaisimcard/myobs';
  var API = 'https://api.github.com/repos/' + REPO + '/releases/latest';

  /* visitor OS */
  function detectOS() {
    var p = ((navigator.userAgentData && navigator.userAgentData.platform) || navigator.platform || '').toLowerCase();
    var ua = navigator.userAgent.toLowerCase();
    if (/android|iphone|ipad|ipod/.test(ua)) return '';
    if (p.indexOf('win') === 0 || /windows/.test(ua)) return 'windows';
    if (/mac/.test(p) || /mac os x|macintosh/.test(ua)) return 'mac';
    if (/linux|x11|cros/.test(p) || /linux|x11/.test(ua)) return 'linux';
    return '';
  }
  var os = detectOS();
  var OS_NAME = { windows: 'Windows', mac: 'macOS', linux: 'Linux' };
  var mine = os && document.querySelector('.dl[data-os="' + os + '"]');
  if (mine && mine.classList.contains('dl-soon')) {
    mine.classList.add('is-you');
    document.getElementById('hero-fine').textContent = OS_NAME[os] + ' builds are coming soon \u00b7 Windows available now';
    mine = null;
  } else if (mine) {
    mine.classList.add('is-you');
    mine.parentNode.insertBefore(mine, mine.parentNode.firstChild);
    document.getElementById('hero-dl').textContent = 'Download for ' + OS_NAME[os];
  }

  /* asset matching by suffix, tolerant of small name changes */
  var KINDS = {
    'win-setup': /windows.*\.exe$|setup\.exe$/i,
    'win-portable': /windows.*\.zip$/i,
    'mac-dmg': /\.dmg$/i,
    'mac-zip': /mac.*\.zip$/i,
    'linux-deb': /\.deb$/i,
    'linux-appimage': /\.appimage$/i
  };
  var PRIMARY = { windows: 'win-setup', mac: 'mac-dmg', linux: 'linux-deb' };

  function arch(name) {
    if (/universal/i.test(name)) return '';
    if (/arm64|aarch64|apple/i.test(name)) return 'Apple Silicon';
    if (/x86_64|x64|amd64|intel/i.test(name)) return 'Intel';
    return '';
  }
  function size(b) {
    return b >= 1048576 * 1024 ? (b / 1073741824).toFixed(1) + ' GB' : Math.max(1, Math.round(b / 1048576)) + ' MB';
  }
  function el(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text) e.textContent = text;
    return e;
  }

  function fill(rel) {
    var assets = (rel.assets || []).filter(function (a) { return !/\.sha256$/i.test(a.name); });
    var sums = {};
    (rel.assets || []).forEach(function (a) {
      if (/\.sha256$/i.test(a.name)) sums[a.name.replace(/\.sha256$/i, '')] = a.browser_download_url;
    });
    var found = {};

    Object.keys(KINDS).forEach(function (kind) {
      var row = document.querySelector('.dl-row[data-asset="' + kind + '"]');
      if (!row) return;
      var list = assets.filter(function (a) { return KINDS[kind].test(a.name) && !(kind === 'win-portable' && /setup/i.test(a.name)); });
      if (kind === 'mac-zip') list = list.filter(function (a) { return !/windows/i.test(a.name); });
      if (!list.length) return;
      found[kind] = list;
      var label = row.querySelector('.btn').textContent, last = row, pair = null;
      if (list.length > 1) {
        var group = el('div', 'dl-group');
        group.appendChild(el('span', 'dl-label', label));
        pair = el('div', 'dl-pair');
        group.appendChild(pair);
        row.parentNode.insertBefore(group, row);
        pair.appendChild(row);
      }
      list.forEach(function (a, i) {
        var r = i ? row.cloneNode(true) : row;
        if (i) { last.parentNode.insertBefore(r, last.nextSibling); last = r; }
        var btn = r.querySelector('.btn'), ar = pair ? arch(a.name) : '';
        btn.href = a.browser_download_url;
        btn.textContent = ar || (pair ? a.name.replace(/^myobs-[^-]+-/, '').replace(/\.[^.]+$/, '') : label);
        btn.setAttribute('download', '');
        var meta = r.querySelector('.meta');
        meta.textContent = '';
        var ext = a.name.split('.').pop();
        meta.appendChild(el('span', '', /^appimage$/i.test(ext) ? '.AppImage' : '.' + ext.toLowerCase()));
        meta.appendChild(el('span', '', size(a.size)));
        if (sums[a.name]) {
          var s = el('a', '', 'sha256');
          s.href = sums[a.name];
          s.title = a.name + '.sha256';
          meta.appendChild(s);
        }
        meta.title = a.name;
      });
    });

    /* release line */
    var line = document.getElementById('rel');
    line.textContent = '';
    line.appendChild(el('span', 'ver', 'myobs ' + (rel.tag_name || rel.name || '')));
    if (rel.published_at) {
      line.appendChild(el('span', 'sep', '\u00b7'));
      line.appendChild(el('span', '', 'Released ' + new Date(rel.published_at).toLocaleDateString(undefined, { year: 'numeric', month: 'short', day: 'numeric' })));
    }
    line.appendChild(el('span', 'sep', '\u00b7'));
    var notes = el('a', '', 'Release notes');
    notes.href = rel.html_url || 'https://github.com/' + REPO + '/releases/latest';
    line.appendChild(notes);
    line.appendChild(el('span', 'sep', '\u00b7'));
    var all = el('a', '', 'All releases');
    all.href = 'https://github.com/' + REPO + '/releases';
    line.appendChild(all);

    /* hero button goes straight to the visitor's installer when there is exactly one */
    var fine = document.getElementById('hero-fine');
    var p = os && found[PRIMARY[os]];
    if (p && p.length === 1) {
      var hero = document.getElementById('hero-dl');
      hero.href = p[0].browser_download_url;
      hero.setAttribute('download', '');
      fine.textContent = 'myobs ' + rel.tag_name + ' \u00b7 ' + size(p[0].size) + ' \u00b7 Other platforms and portable builds below';
    } else if (rel.tag_name) {
      if (!(os === 'mac' || os === 'linux')) fine.textContent = 'myobs ' + rel.tag_name + ' \u00b7 Windows \u00b7 macOS and Linux coming soon \u00b7 GPL-2.0';
    }
  }

  function load() {
    var KEY = 'myobs-release', TTL = 3600e3;
    if (/[?&]release=/.test(location.search)) KEY = '';
    try {
      if (!KEY) throw 0;
      var c = JSON.parse(sessionStorage.getItem(KEY) || 'null');
      if (c && Date.now() - c.t < TTL) return fill(c.r);
    } catch (e) {}
    if (!window.fetch) return;
    var test = /[?&]release=([\w.\/-]+\.json)(&|$)/.exec(location.search); /* local testing with a saved API response */
    fetch(test ? test[1] : API, { headers: { Accept: 'application/vnd.github+json' } })
      .then(function (r) { if (!r.ok) throw new Error(r.status); return r.json(); })
      .then(function (r) {
        var slim = { tag_name: r.tag_name, name: r.name, published_at: r.published_at, html_url: r.html_url,
          assets: (r.assets || []).map(function (a) { return { name: a.name, size: a.size, browser_download_url: a.browser_download_url }; }) };
        try { if (KEY) sessionStorage.setItem(KEY, JSON.stringify({ t: Date.now(), r: slim })); } catch (e) {}
        fill(slim);
      })
      .catch(function () { /* keep the static links to releases/latest */ });
  }
  load();

  /* lightbox */
  var lb = document.getElementById('lightbox'), lbImg = lb.querySelector('img');
  document.querySelectorAll('.shot img').forEach(function (img) {
    function miss() { img.closest('.shot').classList.add('missing'); }
    img.addEventListener('error', miss);
    if (img.complete && !img.naturalWidth) miss();
    img.addEventListener('click', function () {
      lbImg.src = img.currentSrc || img.src; lbImg.alt = img.alt; lb.hidden = false;
    });
  });
  function close() { lb.hidden = true; lbImg.removeAttribute('src'); }
  lb.addEventListener('click', close);
  document.addEventListener('keydown', function (e) { if (e.key === 'Escape') close(); });
})();
