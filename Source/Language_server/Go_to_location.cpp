module;

#include <filesystem>
#include <optional>
#include <variant>
#include <vector>

#include <lsp/types.h>

module iris.language_server.go_to_location;

import iris.compiler.analysis;
import iris.compiler.validation;
import iris.core;
import iris.core.declarations;
import iris.core.types;
import iris.language_server.core;
import iris.language_server.location;
import iris.parser.parse_tree;

namespace iris::language_server
{
    static lsp::TextDocument_DefinitionResult create_result(
        std::filesystem::path const& target_file_path,
        iris::Source_range const& target_range,
        iris::Source_range const& target_selection_range,
        bool const client_supports_definition_link
    )
    {
        if (client_supports_definition_link)
        {
            std::vector<lsp::DefinitionLink> links;

            links.push_back(
                lsp::LocationLink
                {
                    .targetUri = lsp::DocumentUri::fromPath(target_file_path.generic_string()),
                    .targetRange = to_lsp_range(target_range),
                    .targetSelectionRange = to_lsp_range(target_selection_range),
                    .originSelectionRange = std::nullopt,
                }
            );

            return links;
        }
        else
        {
            std::vector<lsp::Location> locations;

            locations.push_back(
                lsp::Location
                {
                    .uri = lsp::DocumentUri::fromPath(target_file_path.generic_string()),
                    .range =  to_lsp_range(target_range),
                }
            );

            return locations;
        }
    }

    static lsp::TextDocument_DefinitionResult create_result_from_declaration(
        iris::parser::Parse_tree const& parse_tree,
        Declaration const& declaration,
        bool const client_supports_definition_link
    )
    {
        std::string_view const declaration_name = get_declaration_name(declaration);
        std::optional<iris::Source_range_location> const declaration_location = get_declaration_source_location(declaration);
        if (!declaration_location.has_value() || !declaration_location->file_path.has_value())
            return nullptr;
        
        std::filesystem::path const& target_file_path = declaration_location->file_path.value();
        iris::Source_range const target_range = declaration_location->range;
        iris::Source_range const target_selection_range = create_sub_source_range(target_range, 0, declaration_name.size()).value();

        return create_result(
            target_file_path,
            target_range,
            target_selection_range,
            client_supports_definition_link
        );
    }

    static lsp::TextDocument_DefinitionResult create_result_from_type(
        Declaration_database const& declaration_database,
        iris::parser::Parse_tree const& parse_tree,
        iris::Type_reference const& type,
        bool const client_supports_definition_link
    )
    {
        std::optional<Declaration> const& declaration = find_declaration(declaration_database, type);
        if (!declaration.has_value())
            return nullptr;

        return create_result_from_declaration(
            parse_tree,
            declaration.value(),
            client_supports_definition_link
        );
    }

    static lsp::TextDocument_DefinitionResult create_result_from_variable(
        iris::Module const& core_module,
        iris::compiler::Variable const& variable,
        bool const client_supports_definition_link
    )
    {
        if (!core_module.source_file_path.has_value() || !variable.source_position.has_value())
            return nullptr;
        
        std::filesystem::path const& target_file_path = core_module.source_file_path.value();
        iris::Source_range const target_range = create_source_range(
            variable.source_position->line,
            variable.source_position->column,
            variable.source_position->line,
            variable.source_position->column + variable.name.size()
        );
        iris::Source_range const target_selection_range = target_range;

        return create_result(
            target_file_path,
            target_range,
            target_selection_range,
            client_supports_definition_link
        );
    }

    static lsp::TextDocument_DefinitionResult create_result_from_declaration_member(
        Declaration const& declaration,
        std::string_view const member_name,
        std::optional<iris::Source_position> const& member_source_position,
        bool const client_supports_definition_link
    )
    {
        if (!member_source_position.has_value())
            return nullptr;

        std::optional<iris::Source_range_location> const declaration_location = get_declaration_source_location(declaration);
        if (!declaration_location.has_value() || !declaration_location->file_path.has_value())
            return nullptr;

        std::filesystem::path const& target_file_path = declaration_location->file_path.value();
        iris::Source_range const target_range = create_source_range(
            member_source_position->line,
            member_source_position->column,
            member_source_position->line,
            member_source_position->column + member_name.size()
        );
        iris::Source_range const target_selection_range = target_range;    

        return create_result(
            target_file_path,
            target_range,
            target_selection_range,
            client_supports_definition_link
        );
    }

    // The members of an instance have the positions of the ones in its type constructor. The names in the result can point
    // into `instance_storage`.
    static std::pmr::vector<iris::compiler::Declaration_member_info> get_type_member_infos(
        Declaration_database const& declaration_database,
        iris::Type_reference const& type,
        std::optional<Declaration_instance_storage>& instance_storage
    )
    {
        std::optional<Declaration> const declaration = find_underlying_declaration_or_instance(declaration_database, type, instance_storage);
        if (!declaration.has_value())
            return {};

        return get_instantiate_member_infos(declaration.value());
    }

    lsp::TextDocument_DefinitionResult compute_go_to_definition(
        Declaration_database const& declaration_database,
        iris::parser::Parse_tree const& parse_tree,
        iris::Module const& core_module,
        lsp::Position const position,
        bool const client_supports_definition_link
    )
    {
        std::pmr::polymorphic_allocator<> temporaries_allocator;

        iris::Source_position const& source_position = to_source_position(position);

        std::optional<Declaration> const declaration_optional = find_declaration_that_contains_source_position(
            declaration_database,
            core_module.name,
            source_position
        );
        if (declaration_optional.has_value())
        {
            std::optional<lsp::TextDocument_DefinitionResult> result_optional = std::nullopt;

            auto const process_type = [&](iris::Type_reference const& type) -> bool
            {
                std::optional<iris::Type_reference> const inner_type = find_type_that_contains_source_position(
                    type,
                    source_position
                );
                if (inner_type.has_value())
                {
                    result_optional = create_result_from_type(
                        declaration_database,
                        parse_tree,
                        inner_type.value(),
                        client_supports_definition_link
                    );
                    return true;
                }
                
                return false;
            };

            auto const process_declaration = [&](auto const* const declaration) -> bool
            {
                return visit_type_references(
                    *declaration,
                    process_type
                );
            };

            std::visit(process_declaration, declaration_optional->data);
            if (result_optional.has_value())
                return result_optional.value();

            // The cursor is on the declaration's own name rather than on a type it mentions.
            std::string_view const declaration_name = get_declaration_name(declaration_optional.value());
            std::optional<iris::Source_range_location> const declaration_location = get_declaration_source_location(declaration_optional.value());
            if (declaration_location.has_value())
            {
                std::optional<iris::Source_range> const name_range = create_sub_source_range(declaration_location->range, 0, declaration_name.size());
                if (name_range.has_value() && range_contains_position_inclusive(name_range.value(), source_position))
                {
                    return create_result_from_declaration(parse_tree, declaration_optional.value(), client_supports_definition_link);
                }
            }
        }

        std::optional<iris::Function> const function = find_function_that_contains_source_position(
            core_module,
            source_position
        );
        if (function.has_value())
        {
            std::optional<lsp::TextDocument_DefinitionResult> result_optional = std::nullopt;

            auto const process_type = [&](iris::Type_reference const& type) -> bool
            {
                std::optional<iris::Type_reference> const inner_type = find_type_that_contains_source_position(
                    type,
                    source_position
                );
                if (inner_type.has_value())
                {
                    result_optional = create_result_from_type(
                        declaration_database,
                        parse_tree,
                        inner_type.value(),
                        client_supports_definition_link
                    );
                    return true;
                }
                
                return false;
            };

            visit_type_references(
                function->definition->statements,
                process_type
            );

            if (result_optional.has_value())
                return result_optional.value();

            auto const process_statement = [&](iris::Statement const& statement, iris::compiler::Scope const& scope) -> void
            {
                if (result_optional.has_value())
                    return;

                auto const process_expression = [&](iris::Expression const& expression, iris::Statement const& statement) -> bool
                {
                    if (!expression.source_range.has_value())
                        return false;

                    if (iris::range_contains_position_inclusive(expression.source_range.value(), source_position))
                    {
                        if (std::holds_alternative<iris::Access_expression>(expression.data))
                        {
                            iris::Access_expression const& access_expression = std::get<iris::Access_expression>(expression.data);

                            iris::Expression const& expression_to_access = statement.expressions[access_expression.expression.expression_index];

                            // On the pipeline in `p.in_place(xs)` or `p(xs).count()`, the pipeline
                            // name answers, through the expressions inside the access.
                            bool const is_on_accessed_expression =
                                expression_to_access.source_range.has_value() &&
                                range_contains_position_inclusive(expression_to_access.source_range.value(), source_position);
                            bool const is_accessed_pipeline =
                                find_pipeline_reference(scope, expression_to_access) != nullptr ||
                                iris::compiler::get_pipeline_from_call_expression(scope, statement, expression_to_access) != nullptr;
                            if (is_on_accessed_expression && is_accessed_pipeline)
                                return false;

                            std::optional<iris::Type_reference> const expression_to_access_type = iris::compiler::get_expression_type(
                                core_module.name,
                                function->declaration,
                                scope,
                                statement,
                                expression_to_access,
                                std::nullopt,
                                declaration_database
                            );
                            if (expression_to_access_type.has_value())
                            {
                                std::optional<Declaration> const declaration = find_underlying_declaration(declaration_database, expression_to_access_type.value());
                                if (declaration.has_value())
                                {
                                    // On `Shape` in `Shape.circle`, the expression inside the access answers.
                                    if (is_on_accessed_expression && find_tag_enum(declaration_database, declaration).has_value())
                                        return false;

                                    std::optional<Declaration_instance_storage> instance_storage;
                                    std::pmr::vector<iris::compiler::Declaration_member_info> const member_infos = get_type_member_infos(
                                        declaration_database,
                                        expression_to_access_type.value(),
                                        instance_storage
                                    );

                                    auto const location = std::find_if(
                                        member_infos.begin(),
                                        member_infos.end(),
                                        [&](iris::compiler::Declaration_member_info const& member_info) -> bool { return member_info.member_name == access_expression.member_name; }
                                    );
                                    if (location != member_infos.end())
                                    {
                                        iris::compiler::Declaration_member_info const& member_info = *location;

                                        result_optional = create_result_from_declaration_member(
                                            declaration.value(),
                                            member_info.member_name,
                                            member_info.member_source_position,
                                            client_supports_definition_link
                                        );
                                        return true;
                                    }
                                }
                            }

                            iris::Enum_declaration const* enum_declaration = find_enum_declaration_using_expression(
                                declaration_database,
                                core_module,
                                statement,
                                expression_to_access
                            );
                            if (enum_declaration != nullptr)
                            {
                                if (range_contains_position_inclusive(expression_to_access.source_range.value(), source_position))
                                {
                                    result_optional = create_result_from_declaration(parse_tree, Declaration{.data = enum_declaration}, client_supports_definition_link);
                                    return true;
                                }

                                auto const location = std::find_if(
                                    enum_declaration->values.begin(),
                                    enum_declaration->values.end(),
                                    [&](iris::Enum_value const& member) -> bool { return member.name == access_expression.member_name; }
                                );
                                if (location != enum_declaration->values.end())
                                {
                                    iris::Enum_value const& member = *location;

                                    if (member.source_location.has_value())
                                    {
                                        result_optional = create_result_from_declaration_member(
                                            Declaration{ .data = enum_declaration },
                                            member.name,
                                            iris::Source_position{member.source_location->line, member.source_location->column},
                                            client_supports_definition_link
                                        );
                                        return true;
                                    }
                                }
                            }

                            std::optional<Declaration> const declaration = find_value_declaration_using_expression(
                                declaration_database,
                                core_module,
                                statement,
                                expression
                            );
                            if (declaration.has_value())
                            {
                                result_optional = create_result_from_declaration(parse_tree, declaration.value(), client_supports_definition_link);
                                return true;
                            }

                            return true;
                        }
                        else if (std::holds_alternative<iris::Instantiate_expression>(expression.data))
                        {
                            iris::Instantiate_expression const& instantiate_expression = std::get<iris::Instantiate_expression>(expression.data);

                            auto const instantiate_member_location = std::find_if(
                                instantiate_expression.members.begin(),
                                instantiate_expression.members.end(),
                                [&](Instantiate_member_value_pair const& member) -> bool {
                                    std::optional<iris::Source_range> const member_name_source_range = create_sub_source_range(
                                        member.source_range,
                                        0,
                                        member.member_name.size()
                                    );
                                    return member_name_source_range.has_value() && range_contains_position_inclusive(member_name_source_range.value(), source_position);
                                }
                            );
                            if (instantiate_member_location != instantiate_expression.members.end())
                            {
                                Instantiate_member_value_pair const& member = *instantiate_member_location;

                                std::optional<iris::Type_reference> const type_to_instantiate = get_expression_type(
                                    core_module.name,
                                    function->declaration,
                                    scope,
                                    statement,
                                    expression,
                                    std::nullopt,
                                    declaration_database
                                );
                                if (type_to_instantiate.has_value())
                                {
                                    std::optional<Declaration> const declaration = find_underlying_declaration(declaration_database, type_to_instantiate.value());
                                    if (declaration.has_value())
                                    {
                                        std::optional<Declaration_instance_storage> instance_storage;
                                        std::pmr::vector<iris::compiler::Declaration_member_info> const member_infos = get_type_member_infos(
                                            declaration_database,
                                            type_to_instantiate.value(),
                                            instance_storage
                                        );

                                        auto const member_location = std::find_if(
                                            member_infos.begin(),
                                            member_infos.end(),
                                            [&](iris::compiler::Declaration_member_info const& member_info) -> bool { return member_info.member_name == member.member_name; }
                                        );
                                        if (member_location != member_infos.end() && member_location->member_source_position.has_value())
                                        {
                                            result_optional = create_result_from_declaration_member(
                                                declaration.value(),
                                                member.member_name,
                                                member_location->member_source_position.value(),
                                                client_supports_definition_link
                                            );
                                            return true;
                                        }
                                    }
                                }
                            }
                        }
                        else if (std::holds_alternative<iris::Lambda_expression>(expression.data))
                        {
                            iris::Lambda_expression const& lambda_expression = std::get<iris::Lambda_expression>(expression.data);

                            // Only the head of the literal --- the `lambda` keyword and its parameter
                            // list --- stands for the lambda type. Inside the body the cursor is on
                            // whatever the body itself mentions.
                            bool const is_in_body =
                                !lambda_expression.body.expressions.empty() &&
                                lambda_expression.body.expressions[0].source_range.has_value() &&
                                range_contains_position_inclusive(lambda_expression.body.expressions[0].source_range.value(), source_position);

                            if (!is_in_body)
                            {
                                std::size_t const expression_index = static_cast<std::size_t>(&expression - statement.expressions.data());

                                std::optional<iris::Type_reference> const expected_type = iris::compiler::get_expected_expression_type(
                                    core_module.name,
                                    function->declaration,
                                    scope,
                                    declaration_database,
                                    statement,
                                    std::nullopt,
                                    expression_index
                                );
                                if (expected_type.has_value())
                                {
                                    std::optional<Declaration> const declaration = find_declaration(declaration_database, expected_type.value());
                                    if (declaration.has_value())
                                    {
                                        result_optional = create_result_from_declaration(parse_tree, declaration.value(), client_supports_definition_link);
                                        return true;
                                    }
                                }
                            }
                        }
                        else if (std::holds_alternative<iris::Call_expression>(expression.data))
                        {
                            iris::Call_expression const& call_expression = std::get<iris::Call_expression>(expression.data);

                            iris::Expression const& callee = statement.expressions[call_expression.expression.expression_index];

                            // Calling a lambda-typed value leads to the lambda declaration, the way
                            // calling a function leads to the function it names.
                            if (callee.source_range.has_value() && range_contains_position_inclusive(callee.source_range.value(), source_position))
                            {
                                std::optional<iris::Type_reference> const callee_type = iris::compiler::get_expression_type(
                                    core_module.name,
                                    function->declaration,
                                    scope,
                                    statement,
                                    callee,
                                    std::nullopt,
                                    declaration_database
                                );
                                if (callee_type.has_value())
                                {
                                    std::optional<Declaration> const declaration = find_declaration(declaration_database, callee_type.value());
                                    if (declaration.has_value() && std::holds_alternative<iris::Lambda_declaration const*>(declaration->data))
                                    {
                                        result_optional = create_result_from_declaration(parse_tree, declaration.value(), client_supports_definition_link);
                                        return true;
                                    }
                                }
                            }
                        }
                        else if (std::holds_alternative<iris::Variable_expression>(expression.data))
                        {
                            iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(expression.data);

                            iris::compiler::Variable const* const variable = iris::compiler::find_variable_from_scope(scope, variable_expression.name);
                            if (variable != nullptr)
                            {
                                result_optional = create_result_from_variable(core_module, *variable, client_supports_definition_link);
                                return true;
                            }

                            iris::compiler::Scope_pipeline const* const scope_pipeline = find_pipeline_reference(scope, expression);
                            if (scope_pipeline != nullptr)
                            {
                                iris::Pipeline_expression const& pipeline = *scope_pipeline->pipeline;
                                std::optional<iris::Source_range> const name_range = create_name_source_range(pipeline.name_source_position, pipeline.name);
                                if (name_range.has_value() && core_module.source_file_path.has_value())
                                {
                                    result_optional = create_result(
                                        core_module.source_file_path.value(),
                                        name_range.value(),
                                        name_range.value(),
                                        client_supports_definition_link
                                    );
                                    return true;
                                }
                            }

                            std::optional<Declaration> const declaration = find_declaration(declaration_database, core_module.name, variable_expression.name);
                            if (declaration.has_value())
                            {
                                result_optional = create_result_from_declaration(parse_tree, declaration.value(), client_supports_definition_link);
                                return true;
                            }
                        }
                    }

                    return false;
                };

                visit_expressions(
                    statement,
                    process_expression
                );
            };

            iris::compiler::Scope scope = {};

            iris::compiler::add_parameters_to_scope(
                scope,
                function->declaration->input_parameter_names,
                function->declaration->type.input_parameter_types,
                function->declaration->input_parameter_source_positions
            );
            iris::compiler::add_module_pipelines_to_scope(scope, core_module);

            visit_statements_using_scope_including_lambda_bodies(
                declaration_database,
                core_module,
                function->declaration,
                scope,
                function->definition->statements,
                process_statement
            );

            if (result_optional.has_value())
                return result_optional.value();
        }

        return nullptr;
    }
}
