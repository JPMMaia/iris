module;

#include <filesystem>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include <lsp/types.h>

module iris.language_server.code_action;

import iris.compiler.analysis;
import iris.compiler.diagnostic;
import iris.core;
import iris.core.declarations;
import iris.core.expressions;
import iris.core.formatter;
import iris.core.types;
import iris.language_server.core;
import iris.language_server.location;
import iris.parser.parse_tree;

namespace iris::language_server
{
    static std::uint32_t count_consecutive_spaces(
        std::u8string_view const text,
        std::uint32_t const start_index
    )
    {
        std::uint32_t count = 0;

        for (std::uint32_t index = start_index; index < text.size(); ++index)
        {
            char8_t const current_character = text[index];

            if (current_character == ' ')
            {
                count += 1;
                continue;
            }

            break;
        }

        return count;
    }

    static std::uint32_t calculate_indendation(
        iris::parser::Parse_tree const& parse_tree,
        iris::Source_position const& source_position
    )
    {
        iris::parser::Parse_node const root_node = get_root_node(parse_tree);

        iris::parser::Parse_node const hint_node = iris::parser::get_smallest_node_that_contains_position(
            root_node,
            source_position
        );

        std::uint32_t const start_byte = calculate_byte(
            parse_tree,
            hint_node,
            source_position
        );

        std::uint32_t current_byte = start_byte;
        while (current_byte > 0)
        {
            char8_t const current_character = parse_tree.text[current_byte];
            if (current_character == '\n' || current_character == '\r')
            {
                current_byte += 1;
                std::uint32_t const indentation = count_consecutive_spaces(
                    parse_tree.text,
                    current_byte
                );

                return indentation;
            }

            current_byte -= 1;
        }

        return 0;
    }

    static lsp::WorkspaceEdit create_workspace_edit_from_text_edit(
        std::filesystem::path const& source_file_path,
        iris::Source_range const& range,
        std::string_view const new_text
    )
    {
        lsp::TextEdit text_edit
        {
            .range = to_lsp_range(range),
            .newText = std::string{new_text},
        };

        lsp::Array<lsp::TextEdit> text_edits
        {
            std::move(text_edit)
        };

        lsp::DocumentUri document_uri = lsp::DocumentUri::fromPath(source_file_path.generic_string());

        lsp::Map<lsp::DocumentUri, lsp::Array<lsp::TextEdit>> changes;
        changes[document_uri] = std::move(text_edits);

        lsp::WorkspaceEdit edit
        {
            .changes = std::move(changes),
        };

        return edit;
    }

    std::optional<std::size_t> find_enum_value_index_from_default_value(
        iris::Enum_declaration const& enum_declaration,
        iris::Statement const& member_default_value
    )
    {
        if (member_default_value.expressions.empty())
            return std::nullopt;

        iris::Expression const& first_expression = member_default_value.expressions[0];
        if (std::holds_alternative<iris::Access_expression>(first_expression.data))
        {
            iris::Access_expression const& access_expression = std::get<iris::Access_expression>(first_expression.data);

            auto const location = std::find_if(
                enum_declaration.values.begin(),
                enum_declaration.values.end(),
                [&](iris::Enum_value const& enum_value) -> bool { return enum_value.name == access_expression.member_name; }
            );
            if (location == enum_declaration.values.end())
                return std::nullopt;

            return std::distance(enum_declaration.values.begin(), location);
        }

        return std::nullopt;
    }

    static iris::Statement create_instantiate_member_statement_value(
        Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Struct_declaration const& declaration,
        std::size_t const member_index
    )
    {
        iris::Statement const& member_default_value = declaration.member_default_values[member_index];
        
        iris::Type_reference const& member_type = declaration.member_types[member_index];
        std::optional<Declaration> const member_declaration = find_underlying_declaration(
            declaration_database,
            member_type
        );
        if (!member_declaration.has_value())
            return member_default_value;

        if (std::holds_alternative<iris::Enum_declaration const*>(member_declaration->data))
        {
            std::optional<std::string_view> enum_module_name = get_type_module_name(member_type);
            if (!enum_module_name.has_value() || enum_module_name.value() == core_module.name)
                return member_default_value;

            iris::Enum_declaration const& enum_declaration = *std::get<iris::Enum_declaration const*>(member_declaration->data);
            std::optional<std::size_t> const enum_value_index = find_enum_value_index_from_default_value(
                enum_declaration,
                member_default_value
            );
            if (!enum_value_index.has_value())
                return member_default_value;

            auto const import_location = std::find_if(
                core_module.dependencies.alias_imports.begin(),
                core_module.dependencies.alias_imports.end(),
                [&](Import_module_with_alias const& import_module) { return import_module.module_name == enum_module_name.value(); }
            );
            if (import_location == core_module.dependencies.alias_imports.end())
                return member_default_value;

            std::string_view const import_alias = import_location->alias;

            iris::Statement statement
            {
                .expressions = {
                    iris::Expression
                    {
                        .data = iris::Access_expression
                        {
                            .expression = {
                                .expression_index = 1,
                            },
                            .member_name = enum_declaration.values[enum_value_index.value()].name
                        }
                    },
                    iris::Expression
                    {
                        .data = iris::Access_expression
                        {
                            .expression = {
                                .expression_index = 2,
                            },
                            .member_name = enum_declaration.name
                        }
                    },
                    iris::Expression
                    {
                        .data = iris::Variable_expression
                        {
                            .name = std::pmr::string{import_alias}
                        }
                    }
                }
            };

            return statement;
        }
        else
        {
            return member_default_value;
        }
    }

    static lsp::CodeAction create_add_missing_instantiate_members_code_action(
        Declaration_database const& declaration_database,
        iris::parser::Parse_tree const& parse_tree,
        iris::Module const& core_module,
        iris::Struct_declaration const& declaration,
        iris::Statement const& original_statement,
        iris::Expression const& original_expression,
        iris::Instantiate_expression const& original_instantiate_expression
    )
    {
        iris::Instantiate_expression new_instantiate_expression = original_instantiate_expression;
        std::size_t const original_expression_index = find_expression_index(original_statement, original_expression);
        
        Statement statement = original_statement;
        
        for (std::size_t index = 0; index < declaration.member_names.size(); ++index)
        {
            std::string_view const& member_name = declaration.member_names[index];

            auto const location = std::find_if(
                new_instantiate_expression.members.begin(),
                new_instantiate_expression.members.end(),
                [&](Instantiate_member_value_pair const& member) -> bool { return member.member_name == member_name; }
            );

            if (location == new_instantiate_expression.members.end())
            {
                std::size_t const value_expression_index = statement.expressions.size();
                
                iris::Statement const member_statement = create_instantiate_member_statement_value(
                    declaration_database,
                    core_module,
                    declaration,
                    index
                );

                add_expressions_to_expressions(statement.expressions, member_statement.expressions);

                new_instantiate_expression.members.push_back(
                    iris::Instantiate_member_value_pair
                    {
                        .member_name = std::pmr::string{member_name},
                        .value = {.expression_index = value_expression_index },
                        .source_range = std::nullopt,
                    }
                );
            }
        }

        std::sort(
            new_instantiate_expression.members.begin(),
            new_instantiate_expression.members.end(),
            [&](Instantiate_member_value_pair const& first, Instantiate_member_value_pair const& second)
            {
                for (std::size_t index = 0; index < declaration.member_names.size(); ++index)
                {
                    std::string_view const& member_name = declaration.member_names[index];

                    if (member_name == first.member_name)
                        return true;
                    else if (member_name == second.member_name)
                        return false;
                }

                return false;
            }
        );

        statement.expressions[original_expression_index] = iris::Expression{new_instantiate_expression};

        std::uint32_t const indentation = calculate_indendation(
            parse_tree,
            original_expression.source_range->start
        );

        std::pmr::string const new_text = iris::format_expression(
            core_module,
            statement,
            statement.expressions[original_expression_index],
            indentation,
            false,
            {},
            {}
        );

        lsp::WorkspaceEdit edit = create_workspace_edit_from_text_edit(
            core_module.source_file_path.value(),
            original_expression.source_range.value(),
            new_text
        );

        lsp::CodeActionKind const kind =
            original_instantiate_expression.type == iris::Instantiate_expression_type::Explicit ?
            lsp::CodeActionKind::QuickFix :
            lsp::CodeActionKind::RefactorRewrite;

        return lsp::CodeAction
        {
            .title = "Add missing instantiate members",
            .kind = kind,
            .diagnostics = std::nullopt, // TODO
            .isPreferred = true,
            .edit = std::move(edit),
        };
    }

    static bool is_position_before(
        iris::Source_position const& first,
        iris::Source_position const& second
    )
    {
        if (first.line < second.line)
            return true;

        if (first.line > second.line)
            return false;

        return first.column < second.column;
    }

    static iris::Expression const* find_innermost_instantiate_expression(
        iris::Statement const& statement,
        iris::Source_position const& source_position
    )
    {
        iris::Expression const* innermost = nullptr;

        for (iris::Expression const& expression : statement.expressions)
        {
            if (std::holds_alternative<iris::Instantiate_expression>(expression.data))
            {
                if (iris::range_contains_position_inclusive(expression.source_range.value(), source_position))
                {
                    if (innermost != nullptr)
                    {
                        if (iris::range_contains_position_inclusive(innermost->source_range.value(), expression.source_range->start))
                        {
                            innermost = &expression;
                        }
                    }
                    else
                    {
                        innermost = &expression;
                    }
                }
            }
        }

        return innermost;
    }

    lsp::CodeAction create_add_cast_code_action(
        Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::compiler::Diagnostic const& diagnostic,
        iris::compiler::Diagnostic_mismatch_type_data const& mismatch_data,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::optional<iris::Type_reference> const provided_underlying_type = get_underlying_type(declaration_database, mismatch_data.provided_type);
        std::optional<iris::Type_reference> const expected_underlying_type = get_underlying_type(declaration_database, mismatch_data.expected_type);

        std::pmr::string const provided_type_name = iris::format_type_reference(core_module.dependencies, mismatch_data.provided_type, temporaries_allocator, temporaries_allocator);
        std::pmr::string const provided_underlying_type_name = iris::format_type_reference(core_module.dependencies, provided_underlying_type, temporaries_allocator, temporaries_allocator);

        std::pmr::string const expected_type_name = iris::format_type_reference(core_module.dependencies, mismatch_data.expected_type, temporaries_allocator, temporaries_allocator);
        std::pmr::string const expected_underlying_type_name = iris::format_type_reference(core_module.dependencies, expected_underlying_type, temporaries_allocator, temporaries_allocator);

        iris::Source_range const source_range = iris::create_source_range(
            diagnostic.range.end.line,
            diagnostic.range.end.column,
            diagnostic.range.end.line,
            diagnostic.range.end.column
        );

        std::string const new_text = std::format(" as {}", expected_type_name);

        lsp::WorkspaceEdit edit = create_workspace_edit_from_text_edit(
            core_module.source_file_path.value(),
            source_range,
            new_text
        );

        return lsp::CodeAction
        {
            .title = std::format("Add cast from '{}' to '{}' ('{}' to '{}')", provided_type_name, expected_type_name, provided_underlying_type_name, expected_underlying_type_name),
            .kind = lsp::CodeActionKind::QuickFix,
            .diagnostics = std::nullopt, // TODO
            .isPreferred = true,
            .edit = std::move(edit),
        };
    }

    void add_fix_code_action(
        std::vector<std::variant<lsp::Command, lsp::CodeAction>>& code_actions,
        Declaration_database const& declaration_database,
        iris::parser::Parse_tree const& parse_tree,
        iris::Module const& core_module,
        std::span<iris::compiler::Diagnostic const> const diagnostics,
        lsp::Range const range,
        lsp::CodeActionContext const& context
    )
    {
        iris::Source_range const source_range = to_source_range(range);

        for (iris::compiler::Diagnostic const& diagnostic : diagnostics)
        {
            if (!range_contains_position_inclusive(diagnostic.range, source_range.start))
                continue;

            if (diagnostic.code.has_value())
            {
                iris::compiler::Diagnostic_code const code = diagnostic.code.value();
                if (code == iris::compiler::Diagnostic_code::Type_mismatch)
                {
                    iris::compiler::Diagnostic_mismatch_type_data const mismatch_data = iris::compiler::read_diagnostic_mismatch_type_data(
                        diagnostic.data
                    );

                    lsp::CodeAction code_action = create_add_cast_code_action(
                        declaration_database,
                        core_module,
                        diagnostic,
                        mismatch_data,
                        {}
                    );
                    
                    code_actions.emplace_back(std::move(code_action));
                }
            }
        }
    }

    // Whether the statements after these ones could run.
    static bool ends_with_jump(std::span<iris::Statement const> const statements)
    {
        for (std::size_t index = statements.size(); index > 0; --index)
        {
            iris::Statement const& statement = statements[index - 1];
            if (statement.expressions.empty() || std::holds_alternative<iris::Comment_expression>(statement.expressions[0].data))
                continue;

            return
                std::holds_alternative<iris::Break_expression>(statement.expressions[0].data) ||
                std::holds_alternative<iris::Continue_expression>(statement.expressions[0].data) ||
                std::holds_alternative<iris::Return_expression>(statement.expressions[0].data);
        }

        return false;
    }

    static std::optional<lsp::CodeAction> create_add_missing_cases_code_action(
        Declaration_database const& declaration_database,
        iris::parser::Parse_tree const& parse_tree,
        iris::Module const& core_module,
        iris::Function_declaration const* const function_declaration,
        iris::compiler::Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression
    )
    {
        iris::Switch_expression const& switch_expression = std::get<iris::Switch_expression>(expression.data);

        bool const has_default_case = std::any_of(
            switch_expression.cases.begin(),
            switch_expression.cases.end(),
            [](iris::Switch_case_expression_pair const& switch_case) -> bool { return !switch_case.case_value.has_value(); }
        );
        if (has_default_case || !core_module.source_file_path.has_value())
            return std::nullopt;

        std::optional<iris::Type_reference> const value_type = iris::compiler::get_expression_type(
            core_module.name,
            function_declaration,
            scope,
            statement,
            statement.expressions[switch_expression.value.expression_index],
            std::nullopt,
            declaration_database
        );
        if (!value_type.has_value())
            return std::nullopt;

        iris::Type_reference const case_type = iris::compiler::get_switch_case_type(declaration_database, value_type.value());
        std::optional<Declaration> const enum_declaration = find_enum_or_tag_enum(declaration_database, find_underlying_declaration(declaration_database, case_type));
        if (!enum_declaration.has_value())
            return std::nullopt;

        iris::compiler::Enum_switch_cases const cases = iris::compiler::find_enum_switch_cases(
            declaration_database,
            core_module.name,
            enum_declaration.value(),
            statement,
            switch_expression,
            {}
        );
        if (cases.missing_values.empty())
            return std::nullopt;

        std::string const indentation(calculate_indendation(parse_tree, expression.source_range->start), ' ');
        std::pmr::string const case_type_name = iris::format_type_reference(core_module.dependencies, case_type, {}, {});

        // The text goes before the `}` of the switch, which is already indented.
        std::string new_text;
        if (!switch_expression.cases.empty() && !switch_expression.cases.back().statements.empty() && !ends_with_jump(switch_expression.cases.back().statements))
            new_text += "    break;\n" + indentation;
        for (std::string_view const value : cases.missing_values)
            new_text += std::format("case {0}.{1}:\n{2}    break;\n{2}", case_type_name, value, indentation);

        iris::Source_position const end = expression.source_range->end;
        iris::Source_position const closing_brace{ .line = end.line, .column = end.column - 1 };

        return lsp::CodeAction
        {
            .title = "Add missing cases",
            .kind = lsp::CodeActionKind::QuickFix,
            .diagnostics = std::nullopt, // TODO
            .isPreferred = true,
            .edit = create_workspace_edit_from_text_edit(
                core_module.source_file_path.value(),
                iris::Source_range{ .start = closing_brace, .end = closing_brace },
                new_text
            ),
        };
    }

    lsp::TextDocument_CodeActionResult compute_code_actions(
        Declaration_database const& declaration_database,
        iris::parser::Parse_tree const& parse_tree,
        iris::Module const& core_module,
        std::span<iris::compiler::Diagnostic const> const diagnostics,
        lsp::Range const range,
        lsp::CodeActionContext const& context
    )
    {
        std::vector<std::variant<lsp::Command, lsp::CodeAction>> code_actions;

        add_fix_code_action(code_actions, declaration_database, parse_tree, core_module, diagnostics, range, context);

        iris::Source_range const source_range = to_source_range(range);

        std::optional<iris::Function> const function = find_function_that_contains_source_position(
            core_module,
            source_range.start
        );
        if (function.has_value())
        {
            std::optional<lsp::TextDocument_CodeActionResult> result_optional = std::nullopt;

            auto const process_statement = [&](iris::Statement const& statement, iris::compiler::Scope const& scope) -> bool
            {
                for (iris::Expression const& switch_candidate : statement.expressions)
                {
                    // Only in the first line of the switch, so that it is not offered everywhere in its cases.
                    if (!std::holds_alternative<iris::Switch_expression>(switch_candidate.data) || !switch_candidate.source_range.has_value() || switch_candidate.source_range->start.line != source_range.start.line)
                        continue;

                    std::optional<lsp::CodeAction> code_action = create_add_missing_cases_code_action(
                        declaration_database,
                        parse_tree,
                        core_module,
                        function->declaration,
                        scope,
                        statement,
                        switch_candidate
                    );
                    if (code_action.has_value())
                        code_actions.push_back(std::move(code_action.value()));
                }

                iris::Expression const* expression = find_innermost_instantiate_expression(
                    statement,
                    source_range.start
                );
                if (expression != nullptr)
                {
                    std::optional<iris::Type_reference> const type_to_instantiate = get_expression_type(
                        core_module.name,
                        function->declaration,
                        scope,
                        statement,
                        *expression,
                        std::nullopt,
                        declaration_database
                    );
                    if (type_to_instantiate.has_value())
                    {
                        std::optional<Declaration> const& declaration = find_underlying_declaration(declaration_database, type_to_instantiate.value());
                        if (declaration.has_value() && std::holds_alternative<iris::Struct_declaration const*>(declaration->data))
                        {
                            std::pmr::vector<iris::compiler::Declaration_member_info> const member_infos = iris::compiler::get_declaration_member_infos(
                                declaration.value(),
                                {}
                            );

                            iris::Instantiate_expression const& instantiate_expression = std::get<iris::Instantiate_expression>(expression->data);
                            if (member_infos.size() != instantiate_expression.members.size())
                            {
                                lsp::CodeAction code_action = create_add_missing_instantiate_members_code_action(
                                    declaration_database,
                                    parse_tree,
                                    core_module,
                                    *std::get<iris::Struct_declaration const*>(declaration->data),
                                    statement,
                                    *expression,
                                    instantiate_expression
                                );

                                code_actions.push_back(std::move(code_action));
                                return true;
                            }
                        }
                    }
                }

                return false;
            };

            iris::compiler::Scope scope = {};

            iris::compiler::add_parameters_to_scope(
                scope,
                function->declaration->input_parameter_names,
                function->declaration->type.input_parameter_types,
                function->declaration->input_parameter_source_positions
            );
            iris::compiler::add_module_pipelines_to_scope(scope, core_module);

            iris::compiler::visit_statements_using_scope(
                core_module.name,
                function->declaration,
                scope,
                function->definition->statements,
                declaration_database,
                process_statement
            );
        }

        return code_actions;
    }
}
