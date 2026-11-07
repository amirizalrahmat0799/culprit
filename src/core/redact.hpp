#pragma once
// Masks secrets in text that leaves culprit: what is sent to an AI, and reports people paste into pull
// requests and chats. Logs often carry more than they should:
//
//   password=hunter2, "client_secret": "...", Authorization: Bearer eyJ...   values next to secret-looking keys
//   postgres://shop:hunter2@db:5432/shop                                     passwords in URLs
//   sk-..., ghp_..., AKIA..., xoxb-..., AIza..., JWTs, private key blocks   things that look like keys
//   ali@example.com                                                          email addresses (the domain stays)
//   4111 1111 1111 1111                                                      card numbers (the last 4 digits stay)
//
// Masking is done once, on the way out: rules still see the real text, and the viewers show the log as it
// is. Masking text that is already masked changes nothing.

#include <cstddef>
#include <set>
#include <string>
#include <string_view>

namespace culprit {

/// What was masked. The same value masked again (a password quoted by three lines) is counted once.
struct Redaction {
    enum class Kind { Secret, Email, Card };
    size_t secrets = 0;  // passwords, tokens, API keys, passwords in URLs, private keys
    size_t emails = 0;
    size_t cards = 0;
    std::set<std::string> seen;  // the values counted, so they're counted once; kept in memory only

    size_t total() const { return secrets + emails + cards; }
    void add(Kind kind, std::string_view value);
    Redaction& operator+=(const Redaction& o);
};

struct RedactOptions {
    /// Values next to secret-looking keys (password=..., "token": "..."). Off for source code, where
    /// `password = read()` is code, not a value; culprit's investigator masks those lines its own way.
    bool key_values = true;
    bool emails = true;
    bool cards = true;
};

/// Masks in place; returns how many places were masked. What was masked is added to `counts`.
size_t redact(std::string& text, Redaction* counts = nullptr, const RedactOptions& options = {});
/// A masked copy.
std::string redacted(std::string_view text, Redaction* counts = nullptr, const RedactOptions& options = {});

/// "3 secrets, 1 email address and 1 card number"; empty when nothing was masked.
std::string redaction_text(const Redaction& r);

}  // namespace culprit
