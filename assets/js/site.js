(function () {
  var menuBtn = document.getElementById('menuToggle');
  var sidebar = document.getElementById('sidebar');
  if (menuBtn && sidebar) {
    menuBtn.setAttribute('aria-controls', 'sidebar');
    menuBtn.setAttribute('aria-expanded', 'false');
    menuBtn.addEventListener('click', function () {
      menuBtn.setAttribute('aria-expanded', String(sidebar.classList.toggle('open')));
    });
  }

  var themeBtn = document.getElementById('themeToggle');
  if (themeBtn) {
    var root = document.documentElement;
    var isDark = function () {
      var current = root.getAttribute('data-theme');
      if (current) return current === 'dark';
      return Boolean(window.matchMedia && window.matchMedia('(prefers-color-scheme: dark)').matches);
    };
    // Says what the button will do, so screen readers know which theme is on.
    var label = function () {
      themeBtn.setAttribute('aria-label', isDark() ? 'Switch to light theme' : 'Switch to dark theme');
    };
    label();
    themeBtn.addEventListener('click', function () {
      var next = isDark() ? 'light' : 'dark';
      root.setAttribute('data-theme', next);
      localStorage.setItem('site-theme', next);
      label();
    });
  }

  var blocks = document.querySelectorAll('.markdown-body pre');
  blocks.forEach(function (pre) {
    var code = pre.querySelector('code');
    if (!code) return;
    var wrapper = document.createElement('div');
    wrapper.className = 'code-wrapper';
    pre.parentNode.insertBefore(wrapper, pre);
    wrapper.appendChild(pre);

    var btn = document.createElement('button');
    btn.className = 'copy-btn';
    btn.type = 'button';
    btn.textContent = 'Copy';
    btn.addEventListener('click', function () {
      var text = code.innerText || code.textContent || '';
      if (!navigator.clipboard) return;
      navigator.clipboard.writeText(text).then(function () {
        btn.textContent = 'Copied';
        setTimeout(function () { btn.textContent = 'Copy'; }, 1600);
      });
    });
    wrapper.appendChild(btn);
  });

  // GitHub-style notes: "> [!NOTE]" renders as a labelled blockquote.
  document.querySelectorAll('.markdown-body blockquote > p:first-child').forEach(function (p) {
    var match = /^\s*\[!(NOTE|TIP|IMPORTANT|WARNING|CAUTION)\]\s*(<br\s*\/?>)?/.exec(p.innerHTML);
    if (!match) return;
    p.innerHTML = p.innerHTML.slice(match[0].length);
    var label = document.createElement('strong');
    label.textContent = match[1].charAt(0) + match[1].slice(1).toLowerCase();
    p.parentNode.insertBefore(label, p);
  });
})();
