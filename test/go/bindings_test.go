package tree_sitter_markdown_test

import (
	"testing"

	grammar "github.com/konomanoasa/tree-sitter-markdown/bindings/go"
	sitter "github.com/tree-sitter/go-tree-sitter"
)

func TestParseEmptyInput(t *testing.T) {
	language := sitter.NewLanguage(grammar.Language())
	parser := sitter.NewParser()
	defer parser.Close()
	if err := parser.SetLanguage(language); err != nil {
		t.Fatal(err)
	}
	tree := parser.Parse([]byte{}, nil)
	if tree == nil {
		t.Fatal("parser returned no tree")
	}
	defer tree.Close()
	if tree.RootNode() == nil {
		t.Fatal("tree has no root node")
	}
}
