#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <catch2/catch_all.hpp>
#include <lsp/types.h>

import iris.compiler;
import iris.compiler.artifact;
import iris.core;
import iris.core.declarations;
import iris.language_server.code_action;
import iris.language_server.completion;
import iris.language_server.go_to_location;
import iris.language_server.hover;
import iris.parser.convertor;
import iris.parser.parse_tree;
import iris.parser.parser;

namespace iris::language_server
{
    namespace
    {
        // A module with the cursor where the text has '$'.
        struct Session
        {
            iris::parser::Parser parser = iris::parser::create_parser();
            std::vector<iris::parser::Parse_tree> trees;
            std::vector<iris::Module> modules;
            iris::Declaration_database declaration_database;
            std::string text;
            lsp::Position position;

            explicit Session(std::string_view const text_with_cursor)
            {
                std::size_t const cursor = text_with_cursor.find('$');
                REQUIRE(cursor != std::string_view::npos);
                position.line = static_cast<std::uint32_t>(std::count(text_with_cursor.begin(), text_with_cursor.begin() + cursor, '\n'));
                std::size_t const line_break = text_with_cursor.rfind('\n', cursor);
                position.character = static_cast<std::uint32_t>(line_break == std::string_view::npos ? cursor : cursor - line_break - 1);

                text = text_with_cursor;
                text.erase(cursor, 1);

                std::pmr::u8string utf_8_text{ reinterpret_cast<char8_t const*>(text.data()), text.size() };
                trees.push_back(iris::parser::parse(parser, std::move(utf_8_text)));

                std::optional<iris::Module> module = iris::parser::parse_node_to_module(
                    trees[0],
                    iris::parser::get_root_node(trees[0]),
                    std::filesystem::path{"C:/test/A.iris"},
                    {},
                    {}
                );
                REQUIRE(module.has_value());
                modules.push_back(std::move(module.value()));

                std::pmr::vector<iris::Module const*> const sorted_modules = iris::compiler::sort_core_modules(modules, {}, {});
                declaration_database = iris::compiler::create_declaration_database_and_add_modules({}, sorted_modules);
            }

            Session(Session const&) = delete;
            Session& operator=(Session const&) = delete;

            ~Session()
            {
                iris::parser::destroy_tree(std::move(trees[0]));
                iris::parser::destroy_parser(std::move(parser));
            }
        };

        std::string const g_declarations = R"(module A;

tagged_union Shape
{
    none;
    circle: Float32;
    box: Box;
}

struct Box
{
    width: Float32 = 1.0f32;
}

enum Result_kind
{
    error,
    value,
}

type_constructor Result(T: Type)
{
    return tagged_union: Result_kind
    {
        error: Int32;
        value: T;
    };
}

type_constructor Either(T: Type)
{
    return union
    {
        number: Int32;
        other: T;
    };
}
)";

        std::vector<std::string> get_completions(std::string_view const text)
        {
            Session const session{ g_declarations + std::string{text} };

            lsp::TextDocument_CompletionResult const result = compute_completion(
                std::vector<iris::compiler::Artifact>{},
                std::vector<iris::Module>{},
                session.modules,
                session.declaration_database,
                session.trees[0],
                session.modules[0],
                session.position
            );

            std::vector<std::string> labels;
            if (!result.isNull())
            {
                for (lsp::CompletionItem const& item : result.get<lsp::CompletionList>().items)
                    labels.push_back(item.label);
            }
            std::sort(labels.begin(), labels.end());
            return labels;
        }

        bool has_completion(std::string_view const text, std::string_view const label)
        {
            std::vector<std::string> const labels = get_completions(text);
            return std::find(labels.begin(), labels.end(), label) != labels.end();
        }

        std::string get_hover(std::string_view const text)
        {
            Session const session{ g_declarations + std::string{text} };
            lsp::TextDocument_HoverResult const result = compute_hover(session.declaration_database, session.trees[0], session.modules[0], session.position);
            if (result.isNull())
                return "";

            std::vector<lsp::MarkedString> const& contents = std::get<std::vector<lsp::MarkedString>>((*result).contents);
            return contents.empty() ? "" : std::string{std::get<lsp::String>(contents[0])};
        }

        // The text of the line of the definition, without its indentation.
        std::string get_definition(std::string_view const text)
        {
            Session const session{ g_declarations + std::string{text} };
            lsp::TextDocument_DefinitionResult const result = compute_go_to_definition(session.declaration_database, session.trees[0], session.modules[0], session.position, true);
            if (result.isNull())
                return "";

            std::vector<lsp::DefinitionLink> const& links = result.get<std::vector<lsp::DefinitionLink>>();
            REQUIRE(links.size() == 1);

            std::size_t start = 0;
            for (std::uint32_t line = 0; line < links[0].targetSelectionRange.start.line; ++line)
                start = session.text.find('\n', start) + 1;
            start = session.text.find_first_not_of(' ', start);
            return session.text.substr(start, session.text.find('\n', start) - start);
        }

        // The text after the code action that adds missing cases, without the declarations.
        std::optional<std::string> add_missing_cases(std::string_view const text)
        {
            Session const session{ g_declarations + std::string{text} };

            lsp::TextDocument_CodeActionResult const result = compute_code_actions(
                session.declaration_database,
                session.trees[0],
                session.modules[0],
                {},
                lsp::Range{ .start = session.position, .end = session.position },
                {}
            );
            if (result.isNull())
                return std::nullopt;

            for (std::variant<lsp::Command, lsp::CodeAction> const& item : *result)
            {
                lsp::CodeAction const& code_action = std::get<lsp::CodeAction>(item);
                if (code_action.title != "Add missing cases")
                    continue;

                lsp::TextEdit const& edit = code_action.edit->changes->begin()->second[0];
                CHECK(edit.range.start.line == edit.range.end.line);
                CHECK(edit.range.start.character == edit.range.end.character);

                std::size_t offset = 0;
                for (std::uint32_t line = 0; line < edit.range.start.line; ++line)
                    offset = session.text.find('\n', offset) + 1;

                std::string output = session.text;
                output.insert(offset + edit.range.start.character, edit.newText);
                return output.substr(g_declarations.size());
            }

            return std::nullopt;
        }
    }

    TEST_CASE("Completes tagged unions", "[Language_server][Completion][Tagged_union]")
    {
        CHECK(has_completion("\n$\n", "tagged_union"));
        CHECK(has_completion("function run() -> ()\n{\n    var shape: $\n}\n", "Shape"));
        CHECK(has_completion("function run() -> ()\n{\n    var kind = $;\n}\n", "Shape"));
    }

    TEST_CASE("Completes the members of tagged unions", "[Language_server][Completion][Tagged_union]")
    {
        std::vector<std::string> const members{ "box", "circle", "tag" };
        CHECK(get_completions("function run(shape: Shape) -> ()\n{\n    var value = shape.$;\n}\n") == members);
        CHECK(get_completions("function run(shape: *Shape) -> ()\n{\n    var value = shape->$;\n}\n") == members);

        // The values of the tag.
        CHECK(get_completions("function run() -> ()\n{\n    var kind = Shape.$;\n}\n") == std::vector<std::string>{ "box", "circle", "none" });

        CHECK(get_completions("function run() -> ()\n{\n    var shape: Shape = {$};\n}\n") == std::vector<std::string>{ "box", "circle", "none" });

        CHECK(get_completions("function run(result: Result::<Int32>) -> ()\n{\n    var value = result.$;\n}\n") == std::vector<std::string>{ "error", "tag", "value" });
    }

    TEST_CASE("Hovers over tagged unions and the names in their cases", "[Language_server][Hover][Tagged_union]")
    {
        CHECK(get_hover("function run(shape: Sha$pe) -> ()\n{\n}\n") == "tagged_union Shape");

        CHECK(get_hover("function run(shape: Shape) -> ()\n{\n    switch shape\n    {\n    case Shape.circle as rad$ius:\n    default:\n    }\n}\n") == "radius: Float32");
        CHECK(get_hover("function run(shape: *mutable Shape) -> ()\n{\n    switch shape\n    {\n    case Shape.circle as radius:\n        *radi$us = 1.0f32;\n    default:\n    }\n}\n") == "radius: *mutable Float32");
        CHECK(get_hover("function run(result: Result::<Box>) -> ()\n{\n    switch result\n    {\n    case Result_kind.value as val$ue:\n    default:\n    }\n}\n") == "value: Box");
    }

    TEST_CASE("Goes to the definition of the members of tagged unions", "[Language_server][Go_to_location][Tagged_union]")
    {
        CHECK(get_definition("function run(shape: Sha$pe) -> ()\n{\n}\n") == "tagged_union Shape");
        CHECK(get_definition("function run(shape: Shape) -> ()\n{\n    var value = shape.cir$cle;\n}\n") == "circle: Float32;");
        CHECK(get_definition("function run() -> ()\n{\n    var kind = Shape.no$ne;\n}\n") == "none;");
        CHECK(get_definition("function run() -> ()\n{\n    var kind = Sha$pe.none;\n}\n") == "tagged_union Shape");
        CHECK(get_definition("function run() -> ()\n{\n    var shape: Shape = { bo$x: {} };\n}\n") == "box: Box;");
        CHECK(get_definition("function run(result: Result::<Int32>) -> ()\n{\n    var value = result.val$ue;\n}\n") == "value: T;");
        CHECK(get_definition("function run(shape: Shape) -> ()\n{\n    switch shape\n    {\n    case Shape.circle as radius:\n        var copy = radi$us;\n    default:\n    }\n}\n") == "case Shape.circle as radius:");
    }

    TEST_CASE("Finds the members of the unions of type constructors", "[Language_server][Union]")
    {
        std::vector<std::string> const members{ "number", "other" };
        CHECK(get_completions("function run(either: Either::<Box>) -> ()\n{\n    var value = either.$;\n}\n") == members);
        CHECK(get_completions("function run(either: *Either::<Box>) -> ()\n{\n    var value = either->$;\n}\n") == members);
        CHECK(get_completions("function run() -> ()\n{\n    var either: Either::<Box> = {$};\n}\n") == members);

        CHECK(get_definition("function run(either: Either::<Box>) -> ()\n{\n    var value = either.oth$er;\n}\n") == "other: T;");
        CHECK(get_definition("function run() -> ()\n{\n    var either: Either::<Box> = { oth$er: {} };\n}\n") == "other: T;");
    }

    TEST_CASE("Adds the missing cases of a switch", "[Language_server][Code_action][Tagged_union]")
    {
        CHECK(
            add_missing_cases("function run(shape: *Shape) -> ()\n{\n    switch sha$pe\n    {\n    case Shape.circle as radius:\n        run(shape);\n    }\n}\n") ==
            "function run(shape: *Shape) -> ()\n{\n    switch shape\n    {\n    case Shape.circle as radius:\n        run(shape);\n        break;\n    case Shape.none:\n        break;\n    case Shape.box:\n        break;\n    }\n}\n"
        );

        CHECK(
            add_missing_cases("function run(kind: Result_kind) -> (result: Int32)\n{\n    swi$tch kind\n    {\n    case Result_kind.value:\n        return 1;\n    }\n}\n") ==
            "function run(kind: Result_kind) -> (result: Int32)\n{\n    switch kind\n    {\n    case Result_kind.value:\n        return 1;\n    case Result_kind.error:\n        break;\n    }\n}\n"
        );

        CHECK(
            add_missing_cases("function run(result: Result::<Int32>) -> ()\n{\n    switch res$ult\n    {\n    }\n}\n") ==
            "function run(result: Result::<Int32>) -> ()\n{\n    switch result\n    {\n    case Result_kind.error:\n        break;\n    case Result_kind.value:\n        break;\n    }\n}\n"
        );

        CHECK(add_missing_cases("function run(shape: Shape) -> ()\n{\n    switch sha$pe\n    {\n    default:\n    }\n}\n") == std::nullopt);
        CHECK(add_missing_cases("function run(kind: Result_kind) -> ()\n{\n    switch ki$nd\n    {\n    case Result_kind.value:\n    case Result_kind.error:\n    }\n}\n") == std::nullopt);
    }
}
