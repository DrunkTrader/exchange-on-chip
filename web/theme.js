// Light or dark. Runs before the first paint, so the page never flashes in the wrong colours. The
// button wins over the system setting and is remembered, also for the "How it works" page.
'use strict';
{
  const root = document.documentElement;
  const system = matchMedia('(prefers-color-scheme: light)');
  const isLight = () => (root.dataset.theme ? root.dataset.theme === 'light' : system.matches);
  try {
    const saved = localStorage.getItem('theme');
    if (saved) root.dataset.theme = saved;
  } catch { /* storage can be switched off, then the choice lasts until the page closes */ }

  addEventListener('DOMContentLoaded', () => {
    const button = document.getElementById('theme');
    const show = () => {
      button.classList.toggle('light', isLight());
      button.setAttribute('aria-label', isLight() ? 'Use the dark theme' : 'Use the light theme');
      dispatchEvent(new Event('themechange'));  // the canvas has to be painted again
    };
    button.onclick = () => {
      root.dataset.theme = isLight() ? 'dark' : 'light';
      try { localStorage.setItem('theme', root.dataset.theme); } catch { /* as above */ }
      show();
    };
    system.addEventListener('change', show);
    show();
  });
}
