# Copyright 2026 The Pigweed Authors
#
# Licensed under the Apache License, Version 2.0 (the "License"); you may not
# use this file except in compliance with the License. You may obtain a copy of
# the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
# WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
# License for the specific language governing permissions and limitations under
# the License.
"""Search UI tests for pigweed.dev."""

import os
from pathlib import Path
import unittest
from urllib.parse import urljoin, urlparse

from helpers import (
    DocsServer,
    get_chromium_executable,
    get_docs_dir,
)
from playwright.sync_api import Page, sync_playwright


def _get_pigweed_modules() -> list[str]:
    """Returns module names listed in the repository's PIGWEED_MODULES file."""
    # Resolve through Bazel runfiles symlinks back to docs/tests/search_test.py.
    modules_file = (
        Path(os.path.realpath(__file__)).parents[2] / "PIGWEED_MODULES"
    )
    if not modules_file.is_file():
        raise FileNotFoundError(f"PIGWEED_MODULES not found at {modules_file}")
    return modules_file.read_text(encoding="utf-8").split()


class SearchTest(unittest.TestCase):
    """Search UI tests."""

    @classmethod
    def setUpClass(cls):
        cls.docs_dir = get_docs_dir()
        cls.server = DocsServer(cls.docs_dir)
        cls.server.start()

    @classmethod
    def tearDownClass(cls):
        cls.server.stop()

    def _run_search_test(self, viewport: dict[str, int], trigger_selector: str):
        representative_pages = [
            # Sphinx overview page
            "overview.html",
            # Sphinx module subpage
            "pw_string/docs.html",
            # Doxygen group page
            "api/cc/group__pw__string.html",
            # Doxygen class page
            "api/cc/classpw_1_1_status.html",
            # Rustdoc module index
            "rustdoc/pw_status/index.html",
            # Rustdoc enum page
            "rustdoc/pw_status/enum.Error.html",
        ]

        chromium_bin = get_chromium_executable()

        with sync_playwright() as p:
            browser = p.chromium.launch(
                executable_path=chromium_bin,
                headless=True,
            )
            context = browser.new_context(viewport=viewport)
            page = context.new_page()

            for rel_path in representative_pages:
                url = self.server.url_for(rel_path)
                page.goto(url, wait_until="networkidle")

                # Open Pagefind search modal
                search_btn = page.locator(trigger_selector).first
                search_btn.wait_for(state="attached", timeout=5000)
                search_btn.click(force=True)

                # Locate search input inside the modal and submit query
                modal = page.locator("pagefind-modal")
                search_input = modal.locator("input").first
                search_input.wait_for(state="visible", timeout=10000)
                search_input.fill("pw_status")

                # Wait for search result fragment to load and link to be visible
                result_link = modal.locator(
                    "a.pf-result-link, a.pf-heading-link"
                ).first
                result_link.wait_for(state="visible", timeout=20000)

                # Get target href of the result link before clicking
                expected_target = result_link.get_attribute("href")
                self.assertIsNotNone(expected_target)

                # Click the search result and verify navigation to expected page
                result_link.click()
                page.wait_for_load_state("domcontentloaded")

                self.assertTrue(
                    page.url.endswith(expected_target.lstrip("./"))
                    or page.url == expected_target,
                    f"Searching from {rel_path} expected navigation to "
                    f"{expected_target}, got {page.url}",
                )

            browser.close()

    def test_search(self):
        """Verifies searching via Pagefind modal on desktop viewport."""
        self._run_search_test(
            viewport={"width": 1280, "height": 800},
            trigger_selector=(
                "#pw-search-desktop button, .pf-trigger-btn, #pw-search-desktop"
            ),
        )

    def test_search_mobile(self):
        """Verifies searching via Pagefind modal on mobile viewport."""
        self._run_search_test(
            viewport={"width": 375, "height": 667},
            trigger_selector="#pw-search-mobile",
        )

    def test_legacy_searchbox_hidden(self):
        """Verifies that legacy Sphinx #searchbox element is always hidden."""
        chromium_bin = get_chromium_executable()

        with sync_playwright() as p:
            browser = p.chromium.launch(
                executable_path=chromium_bin,
                headless=True,
            )
            for width in [375, 1024, 1440]:
                context = browser.new_context(
                    viewport={"width": width, "height": 800}
                )
                page = context.new_page()
                page.goto(
                    self.server.url_for("index.html"),
                    wait_until="domcontentloaded",
                )

                searchbox = page.locator("#searchbox")
                if searchbox.count() > 0:
                    self.assertFalse(
                        searchbox.first.is_visible(),
                        f"#searchbox should be hidden at viewport width {width}",
                    )
                context.close()

            browser.close()

    def _get_first_search_excerpt(self, query: str) -> str:
        chromium_bin = get_chromium_executable()

        with sync_playwright() as p:
            browser = p.chromium.launch(
                executable_path=chromium_bin,
                headless=True,
            )
            context = browser.new_context(
                viewport={"width": 1280, "height": 800}
            )
            page = context.new_page()
            page.goto(
                self.server.url_for("index.html"),
                wait_until="networkidle",
            )

            # Open Pagefind search modal
            search_btn = page.locator(
                "#pw-search-desktop button, .pf-trigger-btn, #pw-search-desktop"
            ).first
            search_btn.wait_for(state="attached", timeout=5000)
            search_btn.click(force=True)

            # Locate search input inside the modal and submit query
            modal = page.locator("pagefind-modal")
            search_input = modal.locator("input").first
            search_input.wait_for(state="visible", timeout=10000)
            search_input.fill(query)

            # Wait for search result fragment to load
            result_link = modal.locator(
                "a.pf-result-link, a.pf-heading-link"
            ).first
            result_link.wait_for(state="visible", timeout=20000)

            # Retrieve the first result excerpt
            excerpt = modal.locator(".pf-result-excerpt").first
            excerpt.wait_for(state="visible", timeout=20000)
            excerpt_text = excerpt.inner_text()

            browser.close()
            return excerpt_text

    def test_search_excerpt_excludes_skip_link(self):
        """Verifies that the first search result excerpt for
        'Crate pw_log_backend_api' does not include 'Skip to main content'."""
        excerpt_text = self._get_first_search_excerpt(
            "Crate pw_log_backend_api"
        )
        self.assertTrue(
            excerpt_text,
            "Expected search result excerpt to be non-empty",
        )
        self.assertNotIn(
            "Skip to main content",
            excerpt_text,
            f"First search result excerpt should not contain 'Skip to main content', got: {excerpt_text}",
        )

    def test_search_excerpt_excludes_header(self):
        """Verifies that the first search result excerpt for 'Crate pw_base64'
        excludes 'light_mode', ensuring pw-header is excluded from indexing."""
        excerpt_text = self._get_first_search_excerpt("Crate pw_base64")
        self.assertTrue(
            excerpt_text,
            "Expected search result excerpt to be non-empty",
        )
        self.assertNotIn(
            "light_mode",
            excerpt_text,
            f"First search result excerpt should not contain 'light_mode', got: {excerpt_text}",
        )

    def test_search_excerpt_excludes_breadcrumbs(self):
        """Verifies that the first search result excerpt for 'Crate pw_base64'
        excludes 'Home', ensuring breadcrumbs UI is excluded from indexing."""
        excerpt_text = self._get_first_search_excerpt("Crate pw_base64")
        self.assertTrue(
            excerpt_text,
            "Expected search result excerpt to be non-empty",
        )
        self.assertNotIn(
            "Home",
            excerpt_text,
            f"First search result excerpt should not contain 'Home', got: {excerpt_text}",
        )

    def test_search_excerpt_excludes_rustdoc_source(self):
        """Verifies that the first search result excerpt for 'Crate pw_status'
        excludes 'Source', ensuring rustdoc source link UI is excluded."""
        excerpt_text = self._get_first_search_excerpt("Crate pw_status")
        self.assertTrue(
            excerpt_text,
            "Expected search result excerpt to be non-empty",
        )
        self.assertNotIn(
            "Source",
            excerpt_text,
            f"First search result excerpt should not contain 'Source', got: {excerpt_text}",
        )

    def test_search_excerpt_excludes_rustdoc_expand_description(self):
        """Verifies that the first search result excerpt for 'Crate pw_status'
        excludes 'Expand description', ensuring rustdoc hideme button is excluded.
        """
        excerpt_text = self._get_first_search_excerpt("Crate pw_status")
        self.assertTrue(
            excerpt_text,
            "Expected search result excerpt to be non-empty",
        )
        self.assertNotIn(
            "Expand description",
            excerpt_text,
            f"First search result excerpt should not contain 'Expand description', got: {excerpt_text}",
        )

    def test_search_excerpt_excludes_toc_fab(self):
        """Verifies that search result excerpts for 'pw_async2'
        exclude 'toc', ensuring #pw-toc-fab button is excluded."""
        excerpt_text = self._get_first_search_excerpt("pw_async2")
        self.assertTrue(
            excerpt_text,
            "Expected search result excerpt to be non-empty",
        )
        self.assertNotIn(
            "toc",
            excerpt_text,
            f"First search result excerpt should not contain 'toc', got: {excerpt_text}",
        )

    def test_search_excerpt_excludes_collapse_sidebar(self):
        """Verifies that search result excerpts for 'pw_async2'
        exclude 'Collapse Sidebar', ensuring .pst-collapse-sidebar-label is excluded.
        """
        excerpt_text = self._get_first_search_excerpt("pw_async2")
        self.assertTrue(
            excerpt_text,
            "Expected search result excerpt to be non-empty",
        )
        self.assertNotIn(
            "Collapse Sidebar",
            excerpt_text,
            f"First search result excerpt should not contain 'Collapse Sidebar', got: {excerpt_text}",
        )

    def test_search_excerpt_excludes_expand_sidebar(self):
        """Verifies that search result excerpts for 'pw_async2'
        exclude 'Expand Sidebar', ensuring .pst-expand-sidebar-label is excluded.
        """
        excerpt_text = self._get_first_search_excerpt("pw_async2")
        self.assertTrue(
            excerpt_text,
            "Expected search result excerpt to be non-empty",
        )
        self.assertNotIn(
            "Expand Sidebar",
            excerpt_text,
            f"First search result excerpt should not contain 'Expand Sidebar', got: {excerpt_text}",
        )

    def test_search_excerpt_excludes_back_to_top(self):
        """Verifies that search result excerpts for 'pw_async2'
        exclude 'Back to top', ensuring #pst-back-to-top button is excluded."""
        excerpt_text = self._get_first_search_excerpt("pw_async2")
        self.assertTrue(
            excerpt_text,
            "Expected search result excerpt to be non-empty",
        )
        self.assertNotIn(
            "Back to top",
            excerpt_text,
            f"First search result excerpt should not contain 'Back to top', got: {excerpt_text}",
        )

    def test_search_excerpt_excludes_doxygen_footer(self):
        """Verifies that search result excerpts for 'Heap allocate space for tasks'
        exclude 'Generated by', ensuring Doxygen .footer is excluded."""
        excerpt_text = self._get_first_search_excerpt(
            "Heap allocate space for tasks"
        )
        self.assertTrue(
            excerpt_text,
            "Expected search result excerpt to be non-empty",
        )
        self.assertNotIn(
            "Generated by",
            excerpt_text,
            f"First search result excerpt should not contain 'Generated by', got: {excerpt_text}",
        )

    def test_search_excerpt_excludes_doxygen_navrow1(self):
        """Verifies that search result excerpts for 'Heap allocate space for tasks'
        exclude 'Modules', ensuring Doxygen site navigation #navrow1 is excluded.
        """
        excerpt_text = self._get_first_search_excerpt(
            "Heap allocate space for tasks"
        )
        self.assertTrue(
            excerpt_text,
            "Expected search result excerpt to be non-empty",
        )
        self.assertNotIn(
            "Modules",
            excerpt_text,
            f"First search result excerpt should not contain 'Modules', got: {excerpt_text}",
        )

    def test_search_excerpt_excludes_doxygen_loading(self):
        """Verifies that search result excerpts for 'Heap allocate space for tasks'
        exclude 'Loading...', ensuring Doxygen #Loading status UI is excluded.
        """
        excerpt_text = self._get_first_search_excerpt(
            "Heap allocate space for tasks"
        )
        self.assertTrue(
            excerpt_text,
            "Expected search result excerpt to be non-empty",
        )
        self.assertNotIn(
            "Loading...",
            excerpt_text,
            f"First search result excerpt should not contain 'Loading...', got: {excerpt_text}",
        )

    def test_search_excerpt_excludes_doxygen_searching(self):
        """Verifies that search result excerpts for 'EpollDispatcher Member List'
        exclude 'Searching...', ensuring Doxygen #Searching status UI is excluded.
        """
        excerpt_text = self._get_first_search_excerpt(
            "EpollDispatcher Member List"
        )
        self.assertTrue(
            excerpt_text,
            "Expected search result excerpt to be non-empty",
        )
        self.assertNotIn(
            "Searching...",
            excerpt_text,
            f"First search result excerpt should not contain 'Searching...', got: {excerpt_text}",
        )

    def test_search_excerpt_excludes_doxygen_no_matches(self):
        """Verifies that search result excerpts for 'EpollDispatcher Member List'
        exclude 'No Matches', ensuring Doxygen #NoMatches status UI is excluded.
        """
        excerpt_text = self._get_first_search_excerpt(
            "EpollDispatcher Member List"
        )
        self.assertTrue(
            excerpt_text,
            "Expected search result excerpt to be non-empty",
        )
        self.assertNotIn(
            "No Matches",
            excerpt_text,
            f"First search result excerpt should not contain 'No Matches', got: {excerpt_text}",
        )

    def _get_search_result_paths(self, query: str, count: int) -> list[str]:
        """Returns relative paths for up to `count` results for `query`."""
        with sync_playwright() as p:
            browser = p.chromium.launch(
                executable_path=get_chromium_executable(),
                headless=True,
            )
            try:
                context = browser.new_context(
                    viewport={"width": 1280, "height": 800}
                )
                context.route(
                    "**/googletagmanager.com/**", lambda route: route.abort()
                )
                context.route(
                    "**/google-analytics.com/**", lambda route: route.abort()
                )
                (paths,) = self._query_top_search_results(
                    context.new_page(), [query], count=count
                )
            finally:
                browser.close()
        return paths

    def test_search_results_exclude_doxygen_directory_pages(self):
        """Verifies that searching for 'Directory Reference' returns results
        and none of them are Doxygen directory pages (api/cc/dir_*.html)."""
        paths = self._get_search_result_paths("Directory Reference", count=100)
        self.assertTrue(
            paths, "Expected search results for 'Directory Reference'"
        )
        self.assertEqual(
            [path for path in paths if path.startswith("api/cc/dir_")],
            [],
            "Search results should not include Doxygen directory pages",
        )

    def test_search_results_exclude_rustdoc_redirects(self):
        """Verifies that searching for 'Redirecting to' returns results and
        none of them are rustdoc redirect pages. Rustdoc creates a redirect
        page at macro.<name>!.html for every macro."""
        paths = self._get_search_result_paths("Redirecting to", count=100)
        self.assertTrue(paths, "Expected search results for 'Redirecting to'")
        self.assertEqual(
            [path for path in paths if path.endswith("!.html")],
            [],
            "Search results should not include rustdoc redirect pages",
        )

    def test_search_results_exclude_rustdoc_source_links(self):
        """Verifies that searching for 'pw_time' returns results and none of the
        .pf-result-link[href] values match the pattern */rustdoc/src/*."""
        chromium_bin = get_chromium_executable()

        with sync_playwright() as p:
            browser = p.chromium.launch(
                executable_path=chromium_bin,
                headless=True,
            )
            context = browser.new_context(
                viewport={"width": 1280, "height": 800}
            )
            page = context.new_page()
            page.goto(
                self.server.url_for("index.html"),
                wait_until="networkidle",
            )

            # Open Pagefind search modal
            search_btn = page.locator(
                "#pw-search-desktop button, .pf-trigger-btn, #pw-search-desktop"
            ).first
            search_btn.wait_for(state="attached", timeout=5000)
            search_btn.click(force=True)

            # Locate search input inside the modal and submit query
            modal = page.locator("pagefind-modal")
            search_input = modal.locator("input").first
            search_input.wait_for(state="visible", timeout=10000)
            search_input.fill("pw_time")

            # Wait for search result links to appear
            result_links = modal.locator(".pf-result-link")
            result_links.first.wait_for(state="visible", timeout=20000)

            hrefs = [link.get_attribute("href") for link in result_links.all()]
            self.assertGreater(
                len(hrefs),
                0,
                "Expected at least one .pf-result-link for query 'pw_time'",
            )

            for href in hrefs:
                self.assertIsNotNone(href)
                self.assertNotIn(
                    "/rustdoc/src/",
                    href,
                    f"Search result link href should not match */rustdoc/src/*, got: {href}",
                )

            browser.close()

    def _get_top_search_results(
        self, page: Page, query: str, count: int
    ) -> list[str]:
        """Returns relative paths for up to `count` top Pagefind results."""
        page.goto(
            self.server.url_for("index.html"),
            wait_until="networkidle",
        )

        # Open Pagefind search modal
        search_btn = page.locator(
            "#pw-search-desktop button, .pf-trigger-btn, #pw-search-desktop"
        ).first
        search_btn.wait_for(state="attached", timeout=2000)
        search_btn.click(force=True)

        # Locate search input inside the modal and submit query
        modal = page.locator("pagefind-modal")
        search_input = modal.locator("input").first
        search_input.wait_for(state="visible", timeout=2000)
        search_input.fill(query)

        # Pagefind inserts all result <li> placeholders synchronously in rank
        # order, then hydrates each one asynchronously via
        # IntersectionObserver. Scroll and wait per slot so loading order or
        # viewport height cannot skew the top results.
        result_items = modal.locator("li.pf-result")
        result_items.first.wait_for(state="attached", timeout=5000)

        paths: list[str] = []
        for index in range(min(count, result_items.count())):
            # Scroll via evaluate so replacing a skeleton <li> during hydration
            # cannot detach the handle mid-call.
            modal.evaluate(
                "(el, idx) => el.querySelectorAll('li.pf-result')[idx]"
                "?.scrollIntoView({block: 'center'})",
                index,
            )
            link = result_items.nth(index).locator("a.pf-result-link")
            link.first.wait_for(state="visible", timeout=2000)
            href = link.first.get_attribute("href")
            self.assertIsNotNone(
                href,
                f"Expected href on search result {index + 1} for {query!r}",
            )
            assert href is not None
            paths.append(urlparse(urljoin(page.url, href)).path.lstrip("/"))
        return paths

    def test_search_ranking(self):
        """Verifies curated queries return their expected page in the top 5.

        Module homepage queries (every module in PIGWEED_MODULES, searched by
        both its full name and its `pw_`-stripped short name) are already
        covered comprehensively by `test_module_homepage_ranking`.

        Add a case here for non-homepage queries worth guarding against ranking
        regressions, such as:
        - Topic or guide pages (e.g. `Channels`, `detokenization`, `bazelisk`).
        - Category landing pages (e.g. `bazel`).
        - Specific C++ or Rust API reference pages (e.g. `pw::Status`,
          `pw_format` -> Rust crate page).
        - Queries whose expected page differs from the literal module homepage
          (e.g. `rpc` -> `pw_rpc2/docs.html`).
        """
        top_n = 5
        cases = [
            ("Channels", "pw_async2/channels.html"),
            ("rpc", "pw_rpc2/docs.html"),
            ("detokenization", "pw_tokenizer/detokenization.html"),
            ("bazelisk", "build/bazel/install.html"),
            ("bazel", "build/bazel/index.html"),
            ("pw_format", "rustdoc/pw_format/index.html"),
            ("pw::Status", "api/cc/classpw_1_1_status.html"),
        ]
        chromium_bin = get_chromium_executable()

        with sync_playwright() as p:
            browser = p.chromium.launch(
                executable_path=chromium_bin,
                headless=True,
            )
            try:
                context = browser.new_context(
                    viewport={"width": 1280, "height": 800}
                )
                page = context.new_page()
                for query, expected_page in cases:
                    with self.subTest(query=query, expected_page=expected_page):
                        top_results = self._get_top_search_results(
                            page, query, count=top_n
                        )
                        self.assertIn(
                            expected_page,
                            top_results,
                            f"Expected {expected_page!r} in top {top_n} search "
                            f"results for {query!r}, got: {top_results}",
                        )
            finally:
                browser.close()

    def _query_top_search_results(
        self, page: Page, queries: list[str], count: int
    ) -> list[list[str]]:
        """Runs queries against the configured Pagefind instance in one load.

        Reuses the single live PagefindComponents instance configured by
        header.js instead of reloading the page and opening the modal per query,
        which would be prohibitively slow across all modules.
        """
        # Wait for the `load` event so that header.js has finished configuring
        # the Pagefind instance before we search.
        page.goto(
            self.server.url_for("index.html"),
            wait_until="load",
        )
        page.wait_for_function(
            """() => {
              const mgr = window.PagefindComponents?.getInstanceManager?.();
              if (!mgr?.hasInstance?.('default')) return false;
              const inst = mgr.getInstance('default');
              return Boolean(inst?.options?.bundlePath);
            }""",
            timeout=5000,
        )
        raw_results = page.evaluate(
            """async ([queries, count]) => {
              const inst = window.PagefindComponents
                  .getInstanceManager()
                  .getInstance('default');
              await inst.triggerLoad();
              let pending = null;
              inst.on('results', (res) => {
                if (pending && inst.searchTerm === pending.query) {
                  const {resolve} = pending;
                  pending = null;
                  resolve(res);
                }
              });
              const out = [];
              for (const query of queries) {
                const res = await new Promise((resolve, reject) => {
                  const timer = setTimeout(() => {
                    pending = null;
                    reject(new Error(`Timed out searching: ${query}`));
                  }, 5000);
                  pending = {
                    query,
                    resolve: (value) => {
                      clearTimeout(timer);
                      resolve(value);
                    },
                  };
                  inst.triggerSearch(query);
                });
                const urls = [];
                for (const item of (res.results || []).slice(0, count)) {
                  const data = await item.data();
                  urls.push(data.url);
                }
                out.push(urls);
              }
              return out;
            }""",
            [queries, count],
        )
        return [
            [urlparse(urljoin(page.url, u)).path.lstrip("/") for u in urls]
            for urls in raw_results
        ]

    def test_module_homepage_ranking(self):
        """Verifies every module's homepage ranks in the top 5 search results.

        Checks every module listed in PIGWEED_MODULES using:
        - Its full module name (e.g. `pw_async2` -> `pw_async2/docs.html`,
          `docker` -> `docker/docs.html`).
        - For `pw_*` modules, its short name with the leading `pw_` prefix
          stripped (e.g. `async2` -> `pw_async2/docs.html`,
          `log_tokenized` -> `pw_log_tokenized/docs.html`).
        """
        top_n = 5
        modules = _get_pigweed_modules()
        self.assertTrue(modules, "Expected PIGWEED_MODULES to be non-empty")

        cases: list[tuple[str, str]] = []
        for module in modules:
            homepage = f"{module}/docs.html"
            cases.append((module, homepage))
            if module.startswith("pw_"):
                cases.append((module.removeprefix("pw_"), homepage))

        with sync_playwright() as p:
            browser = p.chromium.launch(
                executable_path=get_chromium_executable(),
                headless=True,
            )
            try:
                context = browser.new_context(
                    viewport={"width": 1280, "height": 800}
                )
                context.route(
                    "**/googletagmanager.com/**", lambda route: route.abort()
                )
                context.route(
                    "**/google-analytics.com/**", lambda route: route.abort()
                )
                page = context.new_page()
                results = self._query_top_search_results(
                    page, [query for query, _ in cases], count=top_n
                )
            finally:
                browser.close()

        failures = [
            f"  {query!r}: expected {homepage!r}, got {top}"
            for (query, homepage), top in zip(cases, results, strict=True)
            if homepage not in top
        ]
        if failures:
            self.fail(
                f"{len(failures)} of {len(cases)} module queries did not rank "
                f"the module homepage in the top {top_n}:\n"
                + "\n".join(failures)
            )

    def test_search_result_click_analytics(self):
        """Verifies clicking a search result logs a GA4 select_content event."""
        with sync_playwright() as p:
            browser = p.chromium.launch(
                executable_path=get_chromium_executable(),
                headless=True,
            )
            try:
                context = browser.new_context(
                    viewport={"width": 1280, "height": 800}
                )
                context.route(
                    "**/googletagmanager.com/**", lambda route: route.abort()
                )
                context.route(
                    "**/google-analytics.com/**", lambda route: route.abort()
                )
                page = context.new_page()
                page.goto(
                    self.server.url_for("index.html"),
                    wait_until="domcontentloaded",
                )
                page.evaluate(
                    """() => {
                      const orig = window.gtag;
                      window.gtag = (...args) => {
                        const calls = JSON.parse(
                            sessionStorage.getItem('gtagCalls') || '[]');
                        calls.push(args);
                        sessionStorage.setItem(
                            'gtagCalls', JSON.stringify(calls));
                        return orig(...args);
                      };
                    }"""
                )

                # Pagefind only creates the button when the search trigger is
                # ready to be clicked.
                search_btn = page.locator(
                    "#pw-search-desktop button, .pf-trigger-btn"
                ).first
                search_btn.wait_for(state="attached", timeout=2000)
                search_btn.click(force=True)
                modal = page.locator("pagefind-modal")
                search_input = modal.locator("pagefind-input input").first
                search_input.wait_for(state="visible", timeout=2000)
                search_input.fill("pw_status")

                target_index = 2
                result_items = modal.locator("li.pf-result")
                result_items.nth(target_index).wait_for(
                    state="attached", timeout=5000
                )
                modal.evaluate(
                    "(el, idx) => el.querySelectorAll('li.pf-result')[idx]"
                    "?.scrollIntoView({block: 'center'})",
                    target_index,
                )
                link = (
                    result_items.nth(target_index)
                    .locator("a.pf-result-link")
                    .first
                )
                link.wait_for(state="visible", timeout=5000)
                href = link.get_attribute("href")
                assert href is not None
                expected_id = urlparse(urljoin(page.url, href)).path.lstrip("/")
                with page.expect_navigation(wait_until="domcontentloaded"):
                    link.click()

                events = page.evaluate(
                    """() => JSON.parse(
                        sessionStorage.getItem('gtagCalls') || '[]'
                    )"""
                )
                self.assertEqual(
                    events,
                    [
                        [
                            "event",
                            "select_content",
                            {
                                "content_type": "search_result",
                                "content_id": expected_id,
                                "search_term": "pw_status",
                                "result_position": target_index + 1,
                            },
                        ]
                    ],
                )
            finally:
                browser.close()


if __name__ == "__main__":
    unittest.main()
