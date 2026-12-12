#include "sql/parser.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace minidb::sql {
namespace {

enum class Kind { End, Word, Number, String, Left, Right, Comma, Star, Semicolon, Operator };

struct Token {
    Kind kind;
    std::string_view text;
    std::size_t offset;
};

[[noreturn]] void fail(std::size_t offset, std::string_view message) {
    throw std::invalid_argument("SQL byte " + std::to_string(offset + 1) + ": " + std::string(message));
}

bool digit(char ch) { return ch >= '0' && ch <= '9'; }
bool letter(char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_'; }

bool keyword(std::string_view text, std::string_view word) {
    return std::ranges::equal(text, word, {}, [](char ch) {
        return ch >= 'a' && ch <= 'z' ? static_cast<char>(ch - 'a' + 'A') : ch;
    });
}

class Lexer {
public:
    explicit Lexer(std::string_view input) : input_(input) {}

    Token next() {
        while (std::string_view(" \t\r\n\f\v").find(peek()) != std::string_view::npos) ++pos_;
        const auto start = pos_;
        if (start == input_.size()) return {Kind::End, {}, start};
        const char ch = input_[pos_++];
        switch (ch) {
        case '(': return token(Kind::Left, start);
        case ')': return token(Kind::Right, start);
        case ',': return token(Kind::Comma, start);
        case '*': return token(Kind::Star, start);
        case ';': return token(Kind::Semicolon, start);
        case '\'': return string(start);
        case '=': return token(Kind::Operator, start);
        case '<':
        case '>':
            if (peek() == '=' || (ch == '<' && peek() == '>')) ++pos_;
            return token(Kind::Operator, start);
        case '!':
            if (peek() != '=') fail(start, "expected !=");
            ++pos_;
            return token(Kind::Operator, start);
        default:
            if (letter(ch)) {
                while (letter(peek()) || digit(peek())) ++pos_;
                return token(Kind::Word, start);
            }
            if (digit(ch) || ch == '+' || ch == '-') return number(start, ch);
            fail(start, "unexpected character");
        }
    }

private:
    char peek() const { return pos_ < input_.size() ? input_[pos_] : '\0'; }

    Token token(Kind kind, std::size_t start) const {
        return {kind, input_.substr(start, pos_ - start), start};
    }

    Token string(std::size_t start) {
        while (pos_ < input_.size()) {
            if (input_[pos_++] == '\'') {
                if (peek() != '\'') return token(Kind::String, start);
                ++pos_;
            }
        }
        fail(start, "unterminated string");
    }

    void digits(std::size_t start) {
        if (!digit(peek())) fail(start, "expected digits in number");
        while (digit(peek())) ++pos_;
    }

    Token number(std::size_t start, char first) {
        if (digit(first)) {
            while (digit(peek())) ++pos_;
        } else {
            digits(start);
        }
        if (peek() == '.') {
            ++pos_;
            digits(start);
        }
        if (peek() == 'e' || peek() == 'E') {
            ++pos_;
            if (peek() == '+' || peek() == '-') ++pos_;
            digits(start);
        }
        return token(Kind::Number, start);
    }

    std::string_view input_;
    std::size_t pos_ = 0;
};

class Parser {
public:
    explicit Parser(std::string_view input) : lexer_(input), current_(lexer_.next()) {}

    Statement statement() {
        auto result = body();
        accept(Kind::Semicolon);
        if (current_.kind != Kind::End) fail(current_.offset, "unexpected trailing input");
        return result;
    }

private:
    Token take() { return std::exchange(current_, lexer_.next()); }

    bool accept(Kind kind) {
        if (current_.kind != kind) return false;
        take();
        return true;
    }

    bool accept(std::string_view word) {
        if (current_.kind != Kind::Word || !keyword(current_.text, word)) return false;
        take();
        return true;
    }

    void expect(Kind kind, std::string_view message) {
        if (!accept(kind)) fail(current_.offset, message);
    }

    void expect(std::string_view word) {
        if (!accept(word)) fail(current_.offset, "expected " + std::string(word));
    }

    std::string identifier() {
        constexpr std::string_view reserved[] = {
            "CREATE", "TABLE", "UNIQUE", "INDEX", "INSERT", "INTO", "VALUES", "SELECT",
            "FROM", "WHERE", "UPDATE", "SET", "DELETE", "INT32", "VARCHAR", "FLOAT32", "NULL",
            "AND", "OR", "JOIN", "ORDER", "BY", "LIMIT"
        };
        if (current_.kind != Kind::Word || !isValidIdentifier(current_.text) ||
            std::ranges::any_of(reserved, [&](auto word) { return keyword(current_.text, word); })) {
            fail(current_.offset, "expected identifier");
        }
        return std::string(take().text);
    }

    ColumnType type() {
        if (accept("INT32")) return ColumnType::Int32;
        if (accept("VARCHAR")) return ColumnType::Varchar;
        if (accept("FLOAT32")) return ColumnType::Float32;
        fail(current_.offset, "expected INT32, VARCHAR, or FLOAT32");
    }

    Value literal() {
        if (current_.kind == Kind::String) {
            const auto text = take().text;
            std::string result;
            for (std::size_t i = 1; i < text.size() - 1; ++i) {
                result.push_back(text[i]);
                if (text[i] == '\'') ++i;
            }
            return result;
        }
        if (current_.kind != Kind::Number) fail(current_.offset, "expected literal");
        const auto token = take();
        auto text = token.text;
        if (text.front() == '+') text.remove_prefix(1);
        const auto end = text.data() + text.size();
        if (text.find_first_of(".eE") != std::string_view::npos) {
            float value{};
            const auto converted = std::from_chars(text.data(), end, value);
            if (converted.ec == std::errc{} && converted.ptr == end && std::isfinite(value)) return value;
            fail(token.offset, "FLOAT32 literal out of range");
        }
        std::int32_t value{};
        const auto converted = std::from_chars(text.data(), end, value);
        if (converted.ec == std::errc{} && converted.ptr == end) return value;
        fail(token.offset, "INT32 literal out of range");
    }

    Comparison comparison() {
        if (current_.kind != Kind::Operator) fail(current_.offset, "expected comparison operator");
        const auto op = take().text;
        if (op == "=") return Comparison::Equal;
        if (op == "!=" || op == "<>") return Comparison::NotEqual;
        if (op == "<") return Comparison::Less;
        if (op == "<=") return Comparison::LessEqual;
        if (op == ">") return Comparison::Greater;
        return Comparison::GreaterEqual;
    }

    Predicate predicate() { return {identifier(), comparison(), literal()}; }

    CreateTable create() {
        expect("TABLE");
        auto name = identifier();
        expect(Kind::Left, "expected '('");
        CreateTable result{std::move(name), {}, std::nullopt};
        do {
            if (!result.columns.empty() && accept("UNIQUE")) {
                expect("INDEX");
                auto index = identifier();
                expect(Kind::Left, "expected '('");
                result.index = IndexSpec{std::move(index), identifier()};
                expect(Kind::Right, "expected ')' after index column");
                break;
            }
            result.columns.push_back({identifier(), type()});
        } while (accept(Kind::Comma));
        expect(Kind::Right, "expected ')' after table definition");
        return result;
    }

    Insert insert() {
        expect("INTO");
        auto name = identifier();
        expect("VALUES");
        expect(Kind::Left, "expected '('");
        Tuple values;
        do { values.push_back(literal()); } while (accept(Kind::Comma));
        expect(Kind::Right, "expected ')'");
        return {std::move(name), std::move(values)};
    }

    Select select() {
        std::vector<std::string> columns;
        if (!accept(Kind::Star)) {
            do { columns.push_back(identifier()); } while (accept(Kind::Comma));
        }
        expect("FROM");
        Select result{identifier(), std::move(columns), std::nullopt};
        if (accept("WHERE")) result.where = predicate();
        return result;
    }

    Update update() {
        auto table = identifier();
        expect("SET");
        auto column = identifier();
        if (current_.kind != Kind::Operator || current_.text != "=") fail(current_.offset, "expected '=' after SET column");
        take();
        auto value = literal();
        expect("WHERE");
        return {std::move(table), std::move(column), std::move(value), predicate()};
    }

    Statement body() {
        if (accept("BEGIN")) return TransactionCommand::Begin;
        if (accept("COMMIT")) return TransactionCommand::Commit;
        if (accept("ROLLBACK")) return TransactionCommand::Rollback;
        if (accept("CREATE")) return create();
        if (accept("INSERT")) return insert();
        if (accept("SELECT")) return select();
        if (accept("UPDATE")) return update();
        if (accept("DELETE")) {
            expect("FROM");
            auto table = identifier();
            expect("WHERE");
            return Delete{std::move(table), predicate()};
        }
        fail(current_.offset, "expected a SQL statement or transaction command");
    }

    Lexer lexer_;
    Token current_;
};

} // namespace

Statement parse(std::string_view input) {
    return Parser(input).statement();
}

} // namespace minidb::sql
