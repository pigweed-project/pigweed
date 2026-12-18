// Copyright 2026 The Pigweed Authors
//
// Licensed under the Apache License, Version 2.0 (the "License"); you may not
// use this file except in compliance with the License. You may obtain a copy of
// the License at
//
//     https://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
// WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
// License for the specific language governing permissions and limitations under
// the License.

// How we tune search results. If you change these values, run the ranking
// tests. See "Tune search ranking" in
// //docs/sphinx/contributing/docs/website.rst.
const PAGEFIND_RANKING = {
  // Rank exact matches above longer words that only start with the search
  // term.
  // https://pagefind.app/docs/ranking/#configuring-term-similarity
  termSimilarity: 10.0,
  // Pagefind favors short pages by default. Favor them less so that guides
  // and module homepages can compete with short API reference pages.
  // https://pagefind.app/docs/ranking/#configuring-page-length
  pageLength: 0.25,
  // How much a match in each metadata field boosts a page.
  // https://pagefind.app/docs/ranking/#configuring-metadata-weights
  metaWeights: {
    // Ignore matches in image URLs and image alt text.
    image: 0.0,
    image_alt: 0.0,
    // `alias` is the module name without `pw_`, e.g. `async2`.
    // //docs/sphinx/layout/layout.html adds it to module homepages.
    alias: 8.0,
  },
};

/**
 * Custom element for the Pigweed header bar.
 */
class PwHeader extends HTMLElement {
  connectedCallback() {
    this.setupSkipLink();
    this.setupPagefind();
    this.setupSearch();
    this.setupNavPopovers();
    this.setupMobileMenu();
    if (document.readyState === 'loading') {
      document.addEventListener('DOMContentLoaded', () => {
        this.setupTocFab();
      });
    } else {
      this.setupTocFab();
    }
  }

  /**
   * Sets up the universal skip link: transfers keyboard focus to the target
   * content container when activated.
   */
  setupSkipLink() {
    const skipLink = document.getElementById('pw-skip-link');
    if (!skipLink) return;

    skipLink.addEventListener('click', () => {
      const href = skipLink.getAttribute('href');
      const target = href ? document.querySelector(href) : null;
      if (target) {
        target.tabIndex = -1;
        target.focus();
      }
    });
  }

  /**
   * Sets up the mobile hamburger menu button to toggle the active subsite's
   * navigation menu (Sphinx, Rustdoc, or Doxygen).
   */
  setupMobileMenu() {
    const menuBtn = this.querySelector('#pw-header-menu');
    if (!menuBtn) return;

    const icon = menuBtn.querySelector('.material-symbols-outlined');

    const updateMenuIcon = (isOpen) => {
      menuBtn.setAttribute('aria-expanded', isOpen ? 'true' : 'false');
      if (icon) {
        icon.textContent = isOpen ? 'menu_open' : 'menu';
      }
    };

    const scrollToActiveItem = () => {
      requestAnimationFrame(() => {
        // 1. Rustdoc subsite
        const rustdocActive = document.querySelector(
          'nav.sidebar .current, nav.sidebar [aria-current="page"], nav.sidebar #rustdoc-toc .current',
        );
        const rustdocSidebar = document.querySelector('nav.sidebar');
        if (rustdocActive && rustdocSidebar) {
          const sRect = rustdocSidebar.getBoundingClientRect();
          const aRect = rustdocActive.getBoundingClientRect();
          if (sRect.height > 0) {
            rustdocSidebar.scrollTop = Math.max(
              0,
              aRect.top -
                sRect.top +
                rustdocSidebar.scrollTop -
                sRect.height / 2 +
                aRect.height / 2,
            );
          }
          return;
        }

        // 2. Doxygen subsite
        const doxygenActive = document.querySelector(
          '#side-nav .selected, #side-nav .item.selected, #side-nav a.selected',
        );
        const doxygenSideNav = document.querySelector('#side-nav');
        if (doxygenActive && doxygenSideNav) {
          const sRect = doxygenSideNav.getBoundingClientRect();
          const aRect = doxygenActive.getBoundingClientRect();
          if (sRect.height > 0) {
            doxygenSideNav.scrollTop = Math.max(
              0,
              aRect.top -
                sRect.top +
                doxygenSideNav.scrollTop -
                sRect.height / 2 +
                aRect.height / 2,
            );
          }
          return;
        }

        // 3. Sphinx subsite
        const pwNav = document.querySelector('pw-nav, #pw-nav');
        if (pwNav && typeof pwNav.scrollToActiveItem === 'function') {
          pwNav.scrollToActiveItem();
        }
      });
    };

    menuBtn.addEventListener('click', () => {
      // Close TOC drawer if open
      document.body.classList.remove('pw-sphinx-toc-open');
      const tocFab = document.querySelector('#pw-toc-fab');
      if (tocFab) tocFab.setAttribute('aria-expanded', 'false');

      // 1. Rustdoc subsite
      const rustdocSidebar = document.querySelector(
        'nav.sidebar, .rustdoc .sidebar',
      );
      if (rustdocSidebar) {
        const isShown = rustdocSidebar.classList.contains('shown');
        if (isShown) {
          rustdocSidebar.classList.remove('shown');
          updateMenuIcon(false);
        } else {
          rustdocSidebar.classList.add('shown');
          updateMenuIcon(true);
          scrollToActiveItem();
        }
        return;
      }

      // 2. Doxygen subsite
      const doxygenSideNav = document.querySelector('#side-nav');
      if (doxygenSideNav) {
        const isOpen = document.body.classList.toggle('pw-doxygen-nav-open');
        updateMenuIcon(isOpen);
        if (isOpen) {
          scrollToActiveItem();
        }
        return;
      }

      // 3. Sphinx subsite
      const pwNav = document.querySelector('pw-nav, #pw-nav');
      if (pwNav) {
        const isOpen = document.body.classList.toggle('pw-sphinx-nav-open');
        updateMenuIcon(isOpen);
        if (isOpen) {
          scrollToActiveItem();
        }
        return;
      }
    });

    const closeAllDrawers = () => {
      document.body.classList.remove('pw-sphinx-nav-open');
      document.body.classList.remove('pw-sphinx-toc-open');
      document.body.classList.remove('pw-doxygen-nav-open');
      const rustdocSidebar = document.querySelector(
        'nav.sidebar, .rustdoc .sidebar',
      );
      if (rustdocSidebar) {
        rustdocSidebar.classList.remove('shown');
      }
      updateMenuIcon(false);
      const tocFab = document.querySelector('#pw-toc-fab');
      if (tocFab) tocFab.setAttribute('aria-expanded', 'false');
    };

    // Close menu when clicking on the backdrop outside the drawer
    const backdrop = document.querySelector('#pw-nav-backdrop');
    if (backdrop) {
      backdrop.addEventListener('click', closeAllDrawers);
    }

    // Close mobile drawer when a page or anchor link in Rustdoc or Doxygen
    // sidebars is clicked (excluding Doxygen disclosure toggles).
    document.addEventListener('click', (e) => {
      const link = e.target.closest(
        'nav.sidebar a, .rustdoc .sidebar a, #side-nav .label a:not(.nolink)',
      );
      if (link) {
        closeAllDrawers();
      }
    });

    // Close on Escape key press
    document.addEventListener('keydown', (e) => {
      if (e.key === 'Escape') {
        closeAllDrawers();
      }
    });

    // Reset menu state on viewport resize back to desktop
    const mediaQuery = window.matchMedia('(min-width: 840px)');
    mediaQuery.addEventListener('change', (e) => {
      if (e.matches) {
        closeAllDrawers();
      }
    });
  }

  /**
   * Sets up the floating action button (FAB) for page table of contents (TOC)
   * on Sphinx pages on mobile viewports.
   */
  setupTocFab() {
    const fab = document.querySelector('#pw-toc-fab');
    if (!fab) return;

    const updateTocState = () => {
      const secondarySidebar = document.querySelector(
        '#pst-secondary-sidebar, .bd-sidebar-secondary',
      );
      if (!secondarySidebar) {
        fab.classList.remove('has-toc');
        return;
      }

      const tocEntries = secondarySidebar.querySelectorAll(
        '.toc-entry, nav#pst-page-toc-nav li, nav.page-toc li, nav.page-toc a',
      );
      if (tocEntries.length > 0) {
        fab.classList.add('has-toc');
      } else {
        fab.classList.remove('has-toc');
      }
    };

    updateTocState();
    if (document.readyState === 'loading') {
      document.addEventListener('DOMContentLoaded', updateTocState);
    }
    window.addEventListener('load', updateTocState);

    fab.addEventListener('click', (e) => {
      e.stopPropagation();
      // Close primary navigation if open
      document.body.classList.remove('pw-sphinx-nav-open');
      const menuBtn = document.querySelector('#pw-header-menu');
      if (menuBtn) {
        menuBtn.setAttribute('aria-expanded', 'false');
        const icon = menuBtn.querySelector('.material-symbols-outlined');
        if (icon) icon.textContent = 'menu';
      }

      const isOpen = document.body.classList.toggle('pw-sphinx-toc-open');
      fab.setAttribute('aria-expanded', isOpen ? 'true' : 'false');
    });

    // Close TOC drawer when a TOC link is clicked
    document.addEventListener('click', (e) => {
      const link = e.target.closest(
        '#pst-secondary-sidebar a, .bd-sidebar-secondary a',
      );
      if (link) {
        document.body.classList.remove('pw-sphinx-toc-open');
        fab.setAttribute('aria-expanded', 'false');
      }
    });
  }

  /**
   * Progressive accessibility enhancement: sets aria-expanded on dropdown items
   * and allows dismissing popovers with the Escape key so keyboard users are not
   * trapped inside long dropdown lists.
   */
  setupNavPopovers() {
    const navItems = this.querySelectorAll('.pw-nav-item');
    navItems.forEach((item) => {
      const link = item.querySelector('.pw-nav-link.has-children');
      const popover = item.querySelector('.pw-nav-popover');
      if (!link) return;

      link.setAttribute('aria-expanded', 'false');
      link.setAttribute('aria-haspopup', 'true');

      const openPopover = () => {
        item.classList.remove('is-closed');
        link.setAttribute('aria-expanded', 'true');
      };

      const closePopover = (returnFocus = false) => {
        item.classList.add('is-closed');
        link.setAttribute('aria-expanded', 'false');
        if (returnFocus) {
          link.focus();
        }
      };

      item.addEventListener('mouseenter', () => {
        openPopover();
      });
      item.addEventListener('mouseleave', () => {
        link.setAttribute('aria-expanded', 'false');
        item.classList.remove('is-closed');
      });
      item.addEventListener('focusin', () => {
        if (!item.classList.contains('is-closed')) {
          link.setAttribute('aria-expanded', 'true');
        }
      });
      item.addEventListener('focusout', (e) => {
        if (!item.contains(e.relatedTarget)) {
          link.setAttribute('aria-expanded', 'false');
          item.classList.remove('is-closed');
        }
      });

      item.addEventListener('keydown', (e) => {
        if (e.key === 'Escape') {
          e.preventDefault();
          e.stopPropagation();
          closePopover(true);
        } else if (e.key === 'ArrowDown' && document.activeElement === link) {
          e.preventDefault();
          openPopover();
          const firstItem = popover ? popover.querySelector('a') : null;
          if (firstItem) {
            firstItem.focus();
          }
        }
      });
    });
  }

  /**
   * Sets up search functionality:
   * On small viewports, the mobile search button triggers the Pagefind search
   * modal.
   */
  setupSearch() {
    const mobileBtn = this.querySelector('#pw-search-mobile');
    const desktopTrigger = this.querySelector('#pw-search-desktop');

    if (mobileBtn && desktopTrigger) {
      mobileBtn.addEventListener('click', () => {
        const targetBtn =
          desktopTrigger.querySelector('button, .pf-trigger-btn') ||
          desktopTrigger;
        targetBtn.dispatchEvent(
          new MouseEvent('click', { bubbles: true, cancelable: true }),
        );
      });
    }
  }

  /**
   * Dynamically loads Pagefind assets using the relative site root path so that
   * staging sites, subsites, and local servers load search resources without
   * 404s.
   */
  setupPagefind() {
    const root = window.getSiteRootPath();
    const baseUrl = new URL(root, window.location.href).href;
    const bundleUrl = new URL(`${root}search/`, window.location.href).href;

    const config = document.querySelector('pagefind-config');
    if (config) {
      config.setAttribute('base-url', baseUrl);
      config.setAttribute('bundle-path', bundleUrl);
    }

    if (!document.querySelector('link[data-pagefind-css]')) {
      const link = document.createElement('link');
      link.rel = 'stylesheet';
      link.href = `${root}search/pagefind-component-ui.css`;
      link.setAttribute('data-pagefind-css', '');
      document.head.appendChild(link);
    }

    if (!document.querySelector('script[data-pagefind-js]')) {
      const script = document.createElement('script');
      script.type = 'module';
      script.src = `${root}search/pagefind-component-ui.js`;
      script.setAttribute('data-pagefind-js', '');
      script.addEventListener('load', () => {
        window.PagefindComponents.configureInstance('default', {
          ranking: PAGEFIND_RANKING,
        });
      });
      document.head.appendChild(script);
    }

    // Dynamically inject document path below search result titles.
    const modal = document.querySelector('pagefind-modal');
    if (modal) {
      const processResults = (rootNode) => {
        if (!rootNode) return;
        const links = rootNode.querySelectorAll(
          'a[href]:not([data-path-added])',
        );
        links.forEach((link) => {
          link.setAttribute('data-path-added', 'true');
          const href = link.getAttribute('href');
          if (!href) return;
          const title = link.querySelector(
            '.pagefind-ui__result-title, .pagefind-ui__sub-result-title, ' +
              '[class*="title"]',
          );
          const docPath = formatDocPath(href);
          if (!docPath) return;

          const pathDiv = document.createElement('div');
          pathDiv.className = 'pagefind-ui__result-path';
          pathDiv.textContent = docPath;
          if (title) {
            title.insertAdjacentElement('afterend', pathDiv);
          } else {
            link.appendChild(pathDiv);
          }
        });
      };

      const observeTarget = (target) => {
        if (!target) return;
        processResults(target);
        const observer = new MutationObserver(() => processResults(target));
        observer.observe(target, { childList: true, subtree: true });
      };

      observeTarget(modal);
      if (modal.shadowRoot) {
        observeTarget(modal.shadowRoot);
      }

      // Guard against attaching duplicate click listeners if setupPagefind()
      // runs again for the same modal element.
      if (!modal.hasAttribute('data-analytics-bound')) {
        modal.setAttribute('data-analytics-bound', 'true');
        // Capture before Pagefind's dialog click handler closes the modal.
        modal.addEventListener(
          'click',
          (event) => {
            const link = event.target?.closest?.('pagefind-results a[href]');
            if (!link || typeof window.gtag !== 'function') return;
            const searchTerm =
              modal.querySelector('pagefind-input input')?.value.trim() || '';
            const contentId = formatSearchResultPath(link.getAttribute('href'));
            if (!searchTerm || !contentId) return;
            const resultItem = link.closest('li.pf-result');
            const resultItems = resultItem?.parentElement
              ? Array.from(resultItem.parentElement.children).filter((el) =>
                  el.matches('li.pf-result'),
                )
              : [];
            const resultIndex = resultItem
              ? resultItems.indexOf(resultItem)
              : -1;
            // GA4 recommended `select_content` event with `search_term` and
            // 1-based `result_position` (counts all `li.pf-result` entries,
            // including unhydrated skeletons above the viewport and enclosing
            // sub-heading clicks). Custom parameters must be registered under
            // GA4 Admin > Data display > Custom definitions to appear in
            // standard reports and Explorations (`search_term` is registered as
            // an event-scoped custom dimension; register `result_position` as
            // an event-scoped custom dimension and/or custom metric).
            // https://developers.google.com/analytics/devguides/collection/ga4/reference/events#select_content
            const params = {
              content_type: 'search_result',
              content_id: contentId,
              search_term: searchTerm,
            };
            if (resultIndex >= 0) {
              params.result_position = resultIndex + 1;
            }
            window.gtag('event', 'select_content', params);
          },
          true,
        );
      }
    }
  }
}

/**
 * Resolves a search result href into a clean document relative path.
 */
function formatDocPath(href) {
  if (!href) return '';
  try {
    const rootPathname = new URL(window.getSiteRootPath(), window.location.href)
      .pathname;
    const targetUrl = new URL(href, window.location.href);
    let docPath = targetUrl.pathname;

    if (docPath.startsWith(rootPathname)) {
      docPath = docPath.slice(rootPathname.length);
    } else {
      docPath = docPath.replace(/^\//, '');
    }

    return docPath || 'index.html';
  } catch (e) {
    return href.split('#')[0].split('?')[0].replace(/^\//, '');
  }
}

/**
 * Resolves a search result href into a site-relative path, keeping any hash.
 */
function formatSearchResultPath(href) {
  const docPath = formatDocPath(href);
  if (!docPath) return '';
  try {
    const { hash } = new URL(href, window.location.href);
    return `${docPath}${hash}`;
  } catch (e) {
    const hashIndex = href.indexOf('#');
    return hashIndex >= 0 ? `${docPath}${href.slice(hashIndex)}` : docPath;
  }
}

customElements.define('pw-header', PwHeader);

/**
 * Safely retrieves an item from localStorage.
 *
 * In restrictive browsing contexts (such as sandboxed iframes without
 * allow-same-origin, browsers configured to block third-party cookies/storage,
 * or strict privacy extensions), accessing window.localStorage or calling
 * getItem can throw a SecurityError. Wrapping reads in a try/catch prevents
 * unhandled exceptions from halting component initialization, crashing PwTheme,
 * and blocking subsequent custom element registrations.
 */
function safeGetStorage(key) {
  try {
    return localStorage.getItem(key);
  } catch (e) {
    return null;
  }
}

/**
 * Safely removes an item from localStorage.
 */
function safeRemoveStorage(key) {
  try {
    localStorage.removeItem(key);
  } catch (e) {
    // localStorage might be disabled or unavailable in some contexts
  }
}

/**
 * Safely retrieves an explicit theme choice ('light' or 'dark') from storage.
 * Legacy values such as mode="auto" from older Sphinx theme configurations
 * are ignored so returning users do not experience broken styling.
 */
function getStoredTheme() {
  const theme = safeGetStorage('theme');
  if (theme === 'light' || theme === 'dark') return theme;
  const mode = safeGetStorage('mode');
  if (mode === 'light' || mode === 'dark') return mode;
  return null;
}

/**
 * Custom element for managing theme preferences (light/dark mode) within the
 * header. Root-level theme variables that transcend the header live in
 * theme.css.
 */
class PwTheme extends HTMLElement {
  connectedCallback() {
    this.buttons = this.querySelectorAll('.pw-theme-btn');

    // Clean up legacy non-standard mode/theme values (e.g. mode="auto" or theme="auto")
    const legacyMode = safeGetStorage('mode');
    if (legacyMode && legacyMode !== 'light' && legacyMode !== 'dark') {
      safeRemoveStorage('mode');
    }
    const legacyTheme = safeGetStorage('theme');
    if (legacyTheme && legacyTheme !== 'light' && legacyTheme !== 'dark') {
      safeRemoveStorage('theme');
    }

    const explicitTheme = getStoredTheme();

    const systemTheme =
      window.matchMedia &&
      window.matchMedia('(prefers-color-scheme: dark)').matches
        ? 'dark'
        : 'light';

    const activeTheme = explicitTheme || systemTheme;

    this.setTheme(activeTheme, Boolean(explicitTheme));

    // If the user has not set an explicit theme preference, dynamically follow
    // the system color scheme when the OS preference changes.
    if (!explicitTheme && window.matchMedia) {
      const colorSchemeQuery = window.matchMedia(
        '(prefers-color-scheme: dark)',
      );
      colorSchemeQuery.addEventListener('change', (e) => {
        if (!getStoredTheme()) {
          this.setTheme(e.matches ? 'dark' : 'light', false);
        }
      });
    }

    this.buttons.forEach((btn) => {
      btn.addEventListener('click', () => {
        const theme = btn.getAttribute('data-theme-val');
        if (theme) {
          this.setTheme(theme, true);
        }
      });
    });

    // Re-assert the active Pigweed theme on Back/Forward Cache (bfcache) restoration.
    // Rustdoc's storage script listens to 'pageshow' and runs updateTheme() asynchronously
    // via setTimeout(..., 0), which can otherwise revert or switch data-theme unexpectedly.
    window.addEventListener('pageshow', (event) => {
      if (event.persisted) {
        const currentTheme =
          getStoredTheme() ||
          (window.matchMedia &&
          window.matchMedia('(prefers-color-scheme: dark)').matches
            ? 'dark'
            : 'light');
        this.setTheme(currentTheme, false);
        setTimeout(() => this.setTheme(currentTheme, false), 0);
      }
    });
  }

  setTheme(theme, persist = true) {
    if (theme !== 'light' && theme !== 'dark') {
      theme =
        window.matchMedia &&
        window.matchMedia('(prefers-color-scheme: dark)').matches
          ? 'dark'
          : 'light';
    }

    document.documentElement.setAttribute('data-theme', theme);
    document.documentElement.setAttribute('data-mode', theme);
    document.documentElement.classList.remove(
      'light-mode',
      'dark-mode',
      'auto-mode',
    );
    document.documentElement.classList.add(`${theme}-mode`);

    const buttons = this.buttons || this.querySelectorAll('.pw-theme-btn');
    buttons.forEach((btn) => {
      const isSelected = btn.getAttribute('data-theme-val') === theme;
      if (isSelected) {
        btn.classList.add('active');
        btn.setAttribute('aria-checked', 'true');
      } else {
        btn.classList.remove('active');
        btn.setAttribute('aria-checked', 'false');
      }
    });

    if (persist) {
      try {
        localStorage.setItem('theme', theme);
        localStorage.setItem('mode', theme);
        // Synchronize Rustdoc's theme keys to prevent Rustdoc's storage script
        // from falling back to or activating default themes on page load or
        // Back/Forward Cache (bfcache) restorations.
        localStorage.setItem('rustdoc-theme', theme);
        localStorage.setItem('rustdoc-use-system-theme', 'false');
        localStorage.setItem('rustdoc-preferred-dark-theme', 'dark');
        localStorage.setItem('rustdoc-preferred-light-theme', 'light');
      } catch (e) {
        // localStorage might be disabled or unavailable in some contexts
      }
    }
  }
}

customElements.define('pw-theme', PwTheme);

/**
 * Custom element for Pigweed breadcrumbs.
 */
class PwBreadcrumbs extends HTMLElement {}

customElements.define('pw-breadcrumbs', PwBreadcrumbs);
