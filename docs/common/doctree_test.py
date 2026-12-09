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
"""Unit tests for doctree-read sanitization in docs.common."""

import pickle
from typing import Any
import unittest

from docutils import frontend, nodes  # type: ignore[import-untyped]
from docutils.utils import new_document  # type: ignore[import-untyped]

from docs.common import _detach_subdocuments


class _SentinelEnv:
    """Large-env stand-in attached to shared publisher settings."""


class DoctreeReadTest(unittest.TestCase):
    """Tests that temporary sub-document nodes do not leak settings.env."""

    def test_reparents_subdocument_nodes_before_doctree_pickle(self) -> None:
        """Detaches temporary sub-documents so settings.env is not pickled.

        Regression test for the sphinxarg.ext pickle bloat optimization; see
        https://pwbug.dev/581510858.
        """
        shared_settings: Any = frontend.get_default_settings()
        shared_settings.env = _SentinelEnv()

        root_doc = new_document("cli.rst", shared_settings)
        section = nodes.section()

        # Simulate sphinxarg.ext's render_list(), which parses into a temporary
        # sub-document sharing publisher.settings and appends its children to
        # an unattached section before attaching the section to root_doc.
        sub_doc = new_document(None, shared_settings)
        para = nodes.paragraph(text="Subcommand help")
        sub_doc += para
        section += para
        root_doc += section

        self.assertIs(para.document, sub_doc)

        app: Any = None
        _detach_subdocuments(app, root_doc)
        self.assertIs(para.document, root_doc)

        # Simulate Sphinx's Builder.write_doctree(), which copies settings on
        # root_doc and clears .env only on the copy.
        root_doc.reporter = None
        root_doc.transformer = None
        root_doc.settings = root_doc.settings.copy()
        root_doc.settings.env = None

        pickled = pickle.dumps(root_doc, pickle.HIGHEST_PROTOCOL)
        self.assertNotIn(b"_SentinelEnv", pickled)
        unpickled = pickle.loads(pickled)
        for node in unpickled.findall():
            self.assertIs(node.document, unpickled)
        self.assertIsNone(unpickled.settings.env)


if __name__ == "__main__":
    unittest.main()
