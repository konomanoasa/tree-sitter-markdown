import unittest
from importlib.resources import files
from types import CapsuleType

import tree_sitter_markdown as grammar

from tree_sitter import Language, Parser, Query, QueryCursor


class BindingsTest(unittest.TestCase):
    def test_atx_heading_exposes_its_marker_and_text(self):
        capsule = grammar.language()
        self.assertIsInstance(capsule, CapsuleType)
        language = Language(capsule)
        self.assertEqual(language.name, "markdown")
        source = b"# Title"
        root = Parser(language).parse(source).root_node
        self.assertEqual(root.type, "document")
        self.assertEqual(root.text, source)
        self.assertFalse(root.has_error)
        query = Query(language, grammar.HIGHLIGHTS_QUERY)
        heading = QueryCursor(query).captures(root)["markup.heading"]
        self.assertCountEqual([node.text for node in heading], [b"#", b"Title"])

    def test_package_contains_python_type_files(self):
        package = files(grammar)
        for filename in ("binding.pyi", "py.typed"):
            with self.subTest(filename=filename):
                self.assertTrue(package.joinpath(filename).is_file())


if __name__ == "__main__":
    unittest.main()
