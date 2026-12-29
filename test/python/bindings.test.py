import unittest
from importlib.resources import files
from types import CapsuleType

import tree_sitter_markdown as grammar

from tree_sitter import Language, Parser, Query, QueryCursor


class BindingsTest(unittest.TestCase):
    def test_parse_empty_input_and_run_highlights(self):
        capsule = grammar.language()
        self.assertIsInstance(capsule, CapsuleType)
        language = Language(capsule)
        self.assertEqual(language.name, "markdown")
        root = Parser(language).parse(b"").root_node
        self.assertIsNotNone(root)
        query = Query(language, grammar.HIGHLIGHTS_QUERY)
        QueryCursor(query).captures(root)

    def test_package_contains_python_type_files(self):
        package = files(grammar)
        for filename in ("binding.pyi", "py.typed"):
            with self.subTest(filename=filename):
                self.assertTrue(package.joinpath(filename).is_file())


if __name__ == "__main__":
    unittest.main()
