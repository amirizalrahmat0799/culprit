#include "core/redact.hpp"

#include <array>
#include <cstdint>
#include <vector>

// Hand-written scanners rather than std::regex: they run in one pass over long log entries without the
// recursion that makes std::regex overflow the stack on long lines, and they're easier to keep exact.

namespace culprit {
namespace {

constexpr std::string_view kMask = "[redacted]";

bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_alnum(char c) { return is_alpha(c) || is_digit(c); }
bool is_upper(char c) { return c >= 'A' && c <= 'Z'; }
bool is_lower(char c) { return c >= 'a' && c <= 'z'; }
char lower(char c) { return is_upper(c) ? static_cast<char>(c - 'A' + 'a') : c; }
bool is_space(char c) { return c == ' ' || c == '\t'; }
bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

// characters of a token: a key, an id
bool tok(char c) { return is_alnum(c) || c == '_' || c == '-'; }

bool starts_with(std::string_view s, size_t at, std::string_view p) { return s.substr(at, p.size()) == p; }

bool starts_with_icase(std::string_view s, size_t at, std::string_view p) {
    if (at + p.size() > s.size()) return false;
    for (size_t i = 0; i < p.size(); ++i) {
        if (lower(s[at + i]) != lower(p[i])) return false;
    }
    return true;
}

bool ends_with(std::string_view s, std::string_view e) { return s.size() >= e.size() && s.substr(s.size() - e.size()) == e; }

// ---- private key blocks ----------------------------------------------------------------------------------

size_t private_keys(std::string& s, Redaction& n) {
    size_t count = 0, at = 0;
    while ((at = s.find("-----BEGIN ", at)) != std::string::npos) {
        size_t head_end = s.find("-----", at + 11);
        if (head_end == std::string::npos || s.substr(at, head_end - at).find("PRIVATE KEY") == std::string::npos ||
            s.substr(at, head_end - at).find('\n') != std::string::npos) {
            at += 11;
            continue;
        }
        size_t end = s.find("-----END ", head_end + 5);
        if (end != std::string::npos) {
            size_t close = s.find("-----", end + 9);
            end = close == std::string::npos ? s.size() : close + 5;
        } else {
            end = s.size();  // no end marker (a cut log line): the rest is the key
        }
        const std::string_view mask = "[redacted private key]";
        n.add(Redaction::Kind::Secret, std::string_view(s).substr(at, end - at));
        s.replace(at, end - at, mask);
        at += mask.size();
        ++count;
    }
    return count;
}

// ---- passwords in URLs: scheme://user:password@host -------------------------------------------------------

size_t url_passwords(std::string& s, Redaction& n) {
    size_t count = 0, at = 0;
    while ((at = s.find("://", at)) != std::string::npos) {
        size_t start = at + 3;
        size_t end = start;
        while (end < s.size()) {
            char c = s[end];
            if (c == '/' || c == '?' || c == '#' || is_ws(c) || c == '"' || c == '\'' || c == '<' || c == '>' || c == '`' ||
                c == ',' || c == ')' || c == ']' || c == '}') {
                break;
            }
            ++end;
        }
        std::string_view authority(s.data() + start, end - start);
        size_t user_end = authority.rfind('@');
        size_t colon = user_end == std::string_view::npos ? std::string_view::npos : authority.substr(0, user_end).find(':');
        if (colon != std::string_view::npos && user_end > colon + 1) {
            std::string_view pass = authority.substr(colon + 1, user_end - colon - 1);
            if (pass != kMask && pass.find('[') == std::string_view::npos && pass.front() != '$' && pass.front() != '*') {
                n.add(Redaction::Kind::Secret, pass);
                s.replace(start + colon + 1, pass.size(), kMask);
                ++count;
            }
        }
        at = start;
    }
    return count;
}

// ---- values next to secret-looking keys --------------------------------------------------------------------

enum class KeyKind { None, Strong, Weak, Header };

// the key, lower case with '_', '-' and '.' removed
KeyKind key_kind(std::string_view norm) {
    // strong: whatever follows is a secret
    for (std::string_view k : {"password", "passwd", "pwd", "secret", "apikey", "privatekey", "secretkey", "accesskey",
                               "passphrase", "clientsecret", "dbpass", "pgpassword"}) {
        if (ends_with(norm, k)) return KeyKind::Strong;
    }
    // headers: the value runs to the end of the line
    if (norm == "authorization" || norm == "proxyauthorization" || norm == "cookie" || norm == "setcookie" ||
        norm == "xapikey" || norm == "xauthtoken") {
        return KeyKind::Header;
    }
    // weak: also used in prose ("Invalid token: expired"), so an unquoted value must look like a secret
    for (std::string_view k : {"token", "credential", "credentials", "sessionid", "jsessionid", "signature", "sig"}) {
        if (ends_with(norm, k)) {
            if (k == "sig" && norm != "sig") return KeyKind::None;  // config, rsig ...
            return KeyKind::Weak;
        }
    }
    return KeyKind::None;
}

bool looks_secret(std::string_view v) {
    if (v.size() < 8) return false;
    bool digit = false, up = false, low = false, other = false;
    for (char c : v) {
        if (is_digit(c)) digit = true;
        else if (is_upper(c)) up = true;
        else if (is_lower(c)) low = true;
        else other = true;
    }
    return digit || (up && low) || (other && (up || low));
}

// values that are not secrets: placeholders, references, already masked
bool skip_value(std::string_view v, std::string_view norm) {
    if (v.empty()) return true;
    if (v.front() == '[' || v.front() == '$' || v.front() == '<' || v.front() == '{' || v.front() == '%') return true;  // [FILTERED], ${ENV}, <hidden>
    if (v.find_first_not_of('*') == std::string_view::npos) return true;  // ****
    std::string l;
    for (char c : v) l += lower(c);
    for (std::string_view w : {"null", "none", "nil", "undefined", "true", "false", "(null)", "yes", "no", "redacted", "hidden", "masked",
                               "filtered", "empty", "unset", "required", "missing", "invalid", "expired", "incorrect", "wrong", "mismatch",
                               "not", "is", "ok", "changed", "reset", "set"}) {
        if (l == w) return true;
    }
    // PWD=/app is the current folder, not a password
    if ((norm == "pwd" || norm == "oldpwd") && (v.front() == '/' || v.front() == '~' || v.find(":\\") != std::string_view::npos)) {
        return true;
    }
    // a short number: max_token=4096, retries for a token
    if (v.size() <= 4 && v.find_first_not_of("0123456789") == std::string_view::npos) return true;
    // a hex id: ZooKeeper's sessionid: 0x14ede63a5a70002
    if (v.size() > 2 && v[0] == '0' && (v[1] == 'x' || v[1] == 'X') &&
        v.find_first_not_of("0123456789abcdefABCDEF", 2) == std::string_view::npos) {
        return true;
    }
    // an object printed by a program: Token{a64f992, android.os.BinderProxy@3d2f1a
    size_t id = 0;
    while (id < v.size() && (is_alnum(v[id]) || v[id] == '_' || v[id] == '.' || v[id] == '$')) ++id;
    if (id > 0 && is_alpha(v[0]) && id < v.size()) {
        if (v[id] == '{') return true;
        // Java's Object.toString: the hash after @ is hex
        if (v[id] == '@' && v.size() - id - 1 >= 4 && v.find_first_not_of("0123456789abcdef", id + 1) == std::string_view::npos) return true;
    }
    return false;
}

// an unquoted value after "token:" in prose must look like one token: no paths, no more colons
bool token_like(std::string_view v) {
    if (v.size() < 10 || !looks_secret(v)) return false;
    for (char c : v) {
        if (!(is_alnum(c) || c == '_' || c == '-' || c == '.' || c == '+' || c == '=' || c == '~')) return false;
    }
    return true;
}

size_t key_values(std::string& s, Redaction& n) {
    size_t count = 0;
    size_t i = 0;
    while (i < s.size()) {
        // the start of a key
        if (!(is_alpha(s[i]) || s[i] == '_') || (i > 0 && (is_alnum(s[i - 1]) || s[i - 1] == '_' || s[i - 1] == '.'))) {
            ++i;
            continue;
        }
        size_t k = i;
        while (k < s.size() && (tok(s[k]) || s[k] == '.')) ++k;
        // every key below ends in one of these letters (ignoring a trailing _ - .)
        size_t last = k;
        while (last > i && (s[last - 1] == '_' || s[last - 1] == '-' || s[last - 1] == '.')) --last;
        if (last == i || std::string_view("dtyesnlgDTYESNLG").find(s[last - 1]) == std::string_view::npos || k - i > 80) {
            i = k;
            continue;
        }
        std::string norm;
        for (size_t j = i; j < k; ++j) {
            if (s[j] != '_' && s[j] != '-' && s[j] != '.') norm += lower(s[j]);
        }
        KeyKind kind = norm.size() <= 64 ? key_kind(norm) : KeyKind::None;
        if (kind == KeyKind::None) {
            i = k;
            continue;
        }
        // closing quote of the key: "password": / \"password\": / 'password' =>
        size_t j = k;
        if (j + 1 < s.size() && s[j] == '\\' && (s[j + 1] == '"' || s[j + 1] == '\'')) j += 2;
        else if (j < s.size() && (s[j] == '"' || s[j] == '\'')) ++j;
        while (j < s.size() && is_space(s[j])) ++j;
        if (j >= s.size()) break;
        bool colon = false;
        if (s[j] == '=') {
            if (j + 1 < s.size() && (s[j + 1] == '=' || s[j + 1] == '~')) {  // ==, =~: a comparison
                i = k;
                continue;
            }
            j += (j + 1 < s.size() && s[j + 1] == '>') ? 2 : 1;  // => (Ruby, PHP)
        } else if (s[j] == ':') {
            if (j + 1 < s.size() && s[j + 1] == ':') {  // Token::new
                i = k;
                continue;
            }
            colon = true;
            j += (j + 1 < s.size() && s[j + 1] == '=') ? 2 : 1;
        } else {
            i = k;
            continue;
        }
        while (j < s.size() && is_space(s[j])) ++j;
        if (j >= s.size()) break;

        // the value
        size_t vs = j, ve = j;
        bool quoted = false;
        if (s[j] == '"' || s[j] == '\'' || (s[j] == '\\' && j + 1 < s.size() && (s[j + 1] == '"' || s[j + 1] == '\''))) {
            bool escaped = s[j] == '\\';
            char q = escaped ? s[j + 1] : s[j];
            vs = j + (escaped ? 2 : 1);
            ve = vs;
            while (ve < s.size() && s[ve] != '\n') {
                if (escaped ? (s[ve] == '\\' && ve + 1 < s.size() && s[ve + 1] == q) : s[ve] == q) break;
                if (!escaped && s[ve] == '\\' && ve + 1 < s.size()) ++ve;  // \" inside "..."
                ++ve;
            }
            quoted = true;
        } else if (kind == KeyKind::Header) {
            // to the end of the line (or a closing quote/bracket when it's inside JSON or a map)
            while (ve < s.size() && s[ve] != '\n' && s[ve] != '\r' && s[ve] != '"' && s[ve] != '}' && s[ve] != ']') ++ve;
            while (ve > vs && (is_space(s[ve - 1]) || s[ve - 1] == ',')) --ve;
            // keep the scheme: "Bearer [redacted]"
            size_t sp = vs;
            while (sp < ve && is_alpha(s[sp])) ++sp;
            if (sp < ve && sp > vs && s[sp] == ' ' && norm.find("authorization") != std::string::npos) {
                vs = sp;
                while (vs < ve && s[vs] == ' ') ++vs;
            }
        } else {
            while (ve < s.size() && !is_ws(s[ve]) && s[ve] != ',' && s[ve] != ';' && s[ve] != '&' && s[ve] != ')' &&
                   s[ve] != ']' && s[ve] != '}' && s[ve] != '"' && s[ve] != '\'' && s[ve] != '>' && s[ve] != '#') {
                ++ve;
            }
        }
        std::string_view value(s.data() + vs, ve - vs);
        bool mask = !skip_value(value, norm);
        if (mask && kind == KeyKind::Weak && colon && !quoted) mask = token_like(value);
        if (mask) {
            n.add(Redaction::Kind::Secret, value);
            s.replace(vs, ve - vs, kMask);
            ve = vs + kMask.size();
            ++count;
        }
        i = ve > i ? ve : k;
    }
    return count;
}

// ---- things that look like keys -----------------------------------------------------------------------------

struct Prefix {
    std::string_view text;
    size_t min_rest;  // characters after the prefix
};

constexpr std::array<Prefix, 30> kPrefixes = {{
    {"sk-", 20},          // OpenAI, Anthropic (sk-ant-), OpenRouter (sk-or-), DeepSeek
    {"sk_live_", 10},     // Stripe
    {"sk_test_", 10},
    {"rk_live_", 10},
    {"rk_test_", 10},
    {"whsec_", 16},
    {"ghp_", 20},         // GitHub
    {"gho_", 20},
    {"ghu_", 20},
    {"ghs_", 20},
    {"ghr_", 20},
    {"github_pat_", 20},
    {"glpat-", 16},       // GitLab
    {"xoxb-", 10},        // Slack
    {"xoxp-", 10},
    {"xoxa-", 10},
    {"xoxr-", 10},
    {"xoxs-", 10},
    {"xapp-", 10},
    {"AIza", 30},         // Google
    {"npm_", 30},
    {"hf_", 30},          // Hugging Face
    {"gsk_", 30},         // Groq
    {"csk-", 30},         // Cerebras
    {"pplx-", 30},
    {"xai-", 30},
    {"AKIA", 16},         // AWS access key ids: exactly 16 more, upper case and digits
    {"ASIA", 16},
    {"dop_v1_", 30},      // DigitalOcean
    {"shpat_", 20},       // Shopify
}};

// the first characters of the prefixes above, to skip most positions at once
bool prefix_start(char c) {
    static const auto table = [] {
        std::array<bool, 256> t{};
        for (const Prefix& p : kPrefixes) t[static_cast<unsigned char>(p.text[0])] = true;
        return t;
    }();
    return table[static_cast<unsigned char>(c)];
}

size_t token_length(std::string_view s, size_t at, bool dots) {
    size_t e = at;
    while (e < s.size() && (tok(s[e]) || (dots && s[e] == '.'))) ++e;
    return e - at;
}

size_t base64url(std::string_view s, size_t at) {
    size_t e = at;
    while (e < s.size() && (is_alnum(s[e]) || s[e] == '_' || s[e] == '-')) ++e;
    return e - at;
}

size_t key_tokens(std::string& s, Redaction& n) {
    size_t count = 0;
    size_t i = 0;
    while (i < s.size()) {
        if (i > 0 && (tok(s[i - 1]) || s[i - 1] == '.')) {
            ++i;
            continue;
        }
        size_t len = 0;
        // JWT: header.payload.signature, the first two base64url JSON ("eyJ" is '{"')
        if (starts_with(s, i, "eyJ")) {
            size_t a = base64url(s, i);
            if (a >= 10 && i + a < s.size() && s[i + a] == '.') {
                size_t b = base64url(s, i + a + 1);
                if (b >= 10) {
                    len = a + 1 + b;
                    if (i + len < s.size() && s[i + len] == '.') len += 1 + base64url(s, i + len + 1);
                }
            }
        } else if (starts_with(s, i, "SG.")) {  // SendGrid: SG.<id>.<secret>
            size_t a = base64url(s, i + 3);
            if (a >= 16 && i + 3 + a < s.size() && s[i + 3 + a] == '.') {
                size_t b = base64url(s, i + 4 + a);
                if (b >= 20) len = 4 + a + b;
            }
        } else if (starts_with_icase(s, i, "bearer") && i + 6 < s.size() && is_space(s[i + 6])) {
            size_t t = i + 6;
            while (t < s.size() && is_space(s[t])) ++t;
            size_t e = t;
            while (e < s.size() && (is_alnum(s[e]) || s[e] == '-' || s[e] == '_' || s[e] == '.' || s[e] == '~' || s[e] == '+' ||
                                    s[e] == '/' || s[e] == '=')) {
                ++e;
            }
            if (e - t >= 12 && s.compare(t, kMask.size(), kMask) != 0) {
                n.add(Redaction::Kind::Secret, std::string_view(s).substr(t, e - t));
                s.replace(t, e - t, kMask);
                ++count;
                i = t + kMask.size();
                continue;
            }
        } else if (prefix_start(s[i])) {
            for (const Prefix& p : kPrefixes) {
                if (!starts_with(s, i, p.text)) continue;
                size_t rest = token_length(s, i + p.text.size(), false);
                if (p.text == "AKIA" || p.text == "ASIA") {
                    bool ok = rest == 16;
                    for (size_t j = 0; ok && j < 16; ++j) ok = is_upper(s[i + 4 + j]) || is_digit(s[i + 4 + j]);
                    if (ok) len = 20;
                } else if (rest >= p.min_rest) {
                    len = p.text.size() + rest;
                }
                break;
            }
        }
        if (len > 0) {
            n.add(Redaction::Kind::Secret, std::string_view(s).substr(i, len));
            s.replace(i, len, kMask);
            ++count;
            i += kMask.size();
        } else {
            ++i;
        }
    }
    return count;
}

// ---- email addresses ---------------------------------------------------------------------------------------

bool email_char(char c) { return is_alnum(c) || c == '.' || c == '_' || c == '%' || c == '+' || c == '-'; }

size_t emails(std::string& s, Redaction& n) {
    size_t count = 0, at = 0;
    while ((at = s.find('@', at)) != std::string::npos) {
        size_t l = at;
        while (l > 0 && email_char(s[l - 1])) --l;
        while (l < at && (s[l] == '.' || s[l] == '-')) ++l;  // not from punctuation
        // the domain: labels separated by dots, the last one letters
        size_t r = at + 1, last_label = r, labels = 0;
        while (r < s.size()) {
            size_t label = r;
            while (r < s.size() && (is_alnum(s[r]) || s[r] == '-')) ++r;
            if (r == label) break;
            ++labels;
            last_label = label;
            if (r + 1 < s.size() && s[r] == '.' && is_alnum(s[r + 1])) {
                ++r;
                continue;
            }
            break;
        }
        std::string tld;
        for (size_t j = last_label; j < r; ++j) tld += lower(s[j]);
        bool tld_ok = labels >= 2 && tld.size() >= 2 && tld.size() <= 24;
        for (char c : tld) tld_ok = tld_ok && is_lower(c);
        // logo@2x.png, chunk@1.2.js: file names, not addresses
        for (std::string_view ext : {"png", "jpg", "jpeg", "gif", "svg", "webp", "ico", "js", "mjs", "cjs", "css", "map", "json",
                                     "html", "htm", "txt", "log", "ts", "tsx", "jsx", "md", "xml", "yml", "yaml", "jar", "war",
                                     "class", "py", "rb", "go", "rs", "java", "kt", "so", "dll", "exe", "zip", "gz", "tgz", "pdf"}) {
            if (tld == ext) tld_ok = false;
        }
        bool local_ok = l < at && (r == s.size() || !(is_alnum(s[r]) || s[r] == '_' || s[r] == '@'));
        bool has_alnum = false;
        for (size_t j = l; j < at; ++j) has_alnum = has_alnum || is_alnum(s[j]);
        if (local_ok && has_alnum && tld_ok && (l == 0 || !(s[l - 1] == '[' || s[l - 1] == '/' || s[l - 1] == '@'))) {
            std::string address;
            for (size_t j = l; j < r; ++j) address += lower(s[j]);
            n.add(Redaction::Kind::Email, address);
            s.replace(l, at - l, kMask);
            ++count;
            at = l + kMask.size() + 1;
        } else {
            ++at;
        }
    }
    return count;
}

// ---- card numbers --------------------------------------------------------------------------------------------

bool luhn(std::string_view digits) {
    int sum = 0;
    bool twice = false;
    for (size_t i = digits.size(); i-- > 0;) {
        int d = digits[i] - '0';
        if (twice) {
            d *= 2;
            if (d > 9) d -= 9;
        }
        sum += d;
        twice = !twice;
    }
    return sum % 10 == 0;
}

bool card_prefix(std::string_view d) {
    if (d[0] == '4' || d[0] == '3' || d[0] == '5' || d[0] == '6') {
        if (d[0] == '5') return d[1] >= '1' && d[1] <= '5';  // Mastercard 51-55
        if (d[0] == '3') return d[1] == '4' || d[1] == '7' || d[1] == '5' || d[1] == '6' || d[1] == '0' || d[1] == '8' || d[1] == '9';
        return true;
    }
    if (d[0] == '2') {  // Mastercard 2221-2720
        int four = (d[0] - '0') * 1000 + (d[1] - '0') * 100 + (d[2] - '0') * 10 + (d[3] - '0');
        return four >= 2221 && four <= 2720;
    }
    return false;
}

size_t cards(std::string& s, Redaction& n) {
    size_t count = 0, i = 0;
    while (i < s.size()) {
        if (!is_digit(s[i]) || (i > 0 && (is_alnum(s[i - 1]) || s[i - 1] == '.' || s[i - 1] == '_' || s[i - 1] == '-'))) {
            ++i;
            continue;
        }
        std::string digits;
        std::array<size_t, 8> groups{};
        size_t ngroups = 0, group = 0;
        char sep = 0;
        size_t e = i;
        while (e < s.size()) {
            if (is_digit(s[e])) {
                digits += s[e];
                ++group;
                ++e;
                if (digits.size() > 19) break;
                continue;
            }
            bool can_split = (s[e] == ' ' || s[e] == '-') && e + 1 < s.size() && is_digit(s[e + 1]) && (sep == 0 || sep == s[e]);
            if (!can_split) break;
            sep = s[e];
            if (ngroups < groups.size()) groups[ngroups++] = group;
            group = 0;
            ++e;
        }
        if (ngroups < groups.size()) groups[ngroups++] = group;
        bool boundary = e == s.size() || !(is_alnum(s[e]) || s[e] == '_' || (s[e] == '.' && e + 1 < s.size() && is_digit(s[e + 1])));
        bool ok = boundary && digits.size() >= 13 && digits.size() <= 19 && card_prefix(digits) && luhn(digits) &&
                  digits.find_first_not_of(digits[0]) != std::string::npos;
        if (ok && ngroups > 1) {
            // 4-4-4-4(-3), or Amex/Diners 4-6-5 / 4-6-4
            bool fours = true;
            for (size_t g = 0; g + 1 < ngroups; ++g) fours = fours && groups[g] == 4;
            fours = fours && groups[ngroups - 1] >= 1 && groups[ngroups - 1] <= 4;
            bool amex = ngroups == 3 && groups[0] == 4 && groups[1] == 6 && (groups[2] == 5 || groups[2] == 4);
            ok = fours || amex;
        }
        if (ok) {
            std::string mask = "[card ending " + digits.substr(digits.size() - 4) + "]";
            n.add(Redaction::Kind::Card, digits);
            s.replace(i, e - i, mask);
            ++count;
            i += mask.size();
        } else {
            i = e > i ? e : i + 1;
        }
    }
    return count;
}

}  // namespace

void Redaction::add(Kind kind, std::string_view value) {
    std::string key(1, static_cast<char>('0' + static_cast<int>(kind)));
    key += value;
    if (!seen.insert(std::move(key)).second) return;
    (kind == Kind::Secret ? secrets : kind == Kind::Email ? emails : cards) += 1;
}

Redaction& Redaction::operator+=(const Redaction& o) {
    if (o.seen.empty()) {  // counts without the values: add them as they are
        secrets += o.secrets;
        emails += o.emails;
        cards += o.cards;
        return *this;
    }
    for (const auto& key : o.seen) {
        if (key.empty()) continue;
        add(static_cast<Kind>(key[0] - '0'), std::string_view(key).substr(1));
    }
    return *this;
}

namespace {

size_t lines_pass(std::string& text, Redaction& n, const RedactOptions& options) {
    size_t masked = 0;
    std::string out;
    out.reserve(text.size() + 64);
    std::string line;
    size_t start = 0;
    while (start <= text.size()) {
        size_t nl = text.find('\n', start);
        size_t end = nl == std::string::npos ? text.size() : nl;
        line.assign(text, start, end - start);
        // again until nothing changes: masking one thing can reveal another (a header whose value
        // started with a key), and masked text must stay as it is when masked again
        for (int round = 0; round < 4; ++round) {
            size_t m = url_passwords(line, n);
            if (options.key_values) m += key_values(line, n);
            m += key_tokens(line, n);
            if (options.emails) m += emails(line, n);
            if (options.cards) m += cards(line, n);
            masked += m;
            if (m == 0) break;
        }
        out += line;
        if (nl == std::string::npos) break;
        out += '\n';
        start = nl + 1;
    }
    text.swap(out);
    return masked;
}

}  // namespace

size_t redact(std::string& text, Redaction* counts, const RedactOptions& options) {
    Redaction scratch;
    Redaction& n = counts ? *counts : scratch;
    if (text.empty()) return 0;
    // key blocks span lines; everything else is found within a line, so the rest goes line by line: each
    // replacement then moves only its line, and a long text stays linear
    size_t masked = 0;
    for (int round = 0; round < 3; ++round) {
        size_t keys = private_keys(text, n);
        size_t rest = lines_pass(text, n, options);
        masked += keys + rest;
        if (round > 0 && keys + rest == 0) break;
        if (round == 0 && text.find("-----BEGIN ") == std::string::npos) break;  // the usual case: one pass
    }
    return masked;
}

std::string redacted(std::string_view text, Redaction* counts, const RedactOptions& options) {
    std::string s(text);
    redact(s, counts, options);
    return s;
}

std::string redaction_text(const Redaction& r) {
    std::vector<std::string> parts;
    if (r.secrets) parts.push_back(std::to_string(r.secrets) + (r.secrets == 1 ? " secret" : " secrets"));
    if (r.emails) parts.push_back(std::to_string(r.emails) + (r.emails == 1 ? " email address" : " email addresses"));
    if (r.cards) parts.push_back(std::to_string(r.cards) + (r.cards == 1 ? " card number" : " card numbers"));
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += i + 1 == parts.size() ? " and " : ", ";
        out += parts[i];
    }
    return out;
}

}  // namespace culprit
