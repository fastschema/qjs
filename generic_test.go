package qjs_test

import (
	"go/ast"
	"go/parser"
	"go/token"
	"io/fs"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
)

// Go 1.22.0 can link one copy of a generic function with the jump table of another copy, and the
// program crashes then. It makes such a table for a switch over 5 types or 8 numbers.
func TestGenericFunctionsHaveNoJumpTable(t *testing.T) {
	files := token.NewFileSet()

	packages, err := parser.ParseDir(files, ".", func(info fs.FileInfo) bool {
		return !strings.HasSuffix(info.Name(), "_test.go")
	}, 0)
	require.NoError(t, err)
	require.Contains(t, packages, "qjs")

	generics := 0

	for _, file := range packages["qjs"].Files {
		for _, declaration := range file.Decls {
			function, ok := declaration.(*ast.FuncDecl)
			if !ok || !isGeneric(function) {
				continue
			}

			generics++

			ast.Inspect(function, func(node ast.Node) bool {
				limit := 8

				var body *ast.BlockStmt

				switch node := node.(type) {
				case *ast.TypeSwitchStmt:
					body, limit = node.Body, 5
				case *ast.SwitchStmt:
					body = node.Body
				default:
					return true
				}

				values := 0
				for _, clause := range body.List {
					values += len(clause.(*ast.CaseClause).List)
				}

				assert.Less(t, values, limit, "%s: move the switch of %s to a function that is not generic",
					files.Position(node.Pos()), function.Name.Name)

				return true
			})
		}
	}

	assert.Greater(t, generics, 10)
}

func isGeneric(function *ast.FuncDecl) bool {
	if function.Type.TypeParams != nil {
		return true
	}

	if function.Recv == nil {
		return false
	}

	receiver := function.Recv.List[0].Type
	if pointer, ok := receiver.(*ast.StarExpr); ok {
		receiver = pointer.X
	}

	switch receiver.(type) {
	case *ast.IndexExpr, *ast.IndexListExpr:
		return true
	}

	return false
}
