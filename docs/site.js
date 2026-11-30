// GitHub links from the Pages URL (user.github.io/repo -> github.com/user/repo), and a tiny lightbox.
(function () {
  var h = location.hostname, m = h.match(/^([^.]+)\.github\.io$/);
  if (m) {
    var repo = location.pathname.split('/').filter(Boolean)[0] || (m[1] + '.github.io');
    var base = 'https://github.com/' + m[1] + '/' + repo + '/';
    document.querySelectorAll('[data-gh]').forEach(function (a) { a.href = base + a.getAttribute('data-gh'); });
  }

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
