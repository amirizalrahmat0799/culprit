#include "check.hpp"
#include "core/analyzer.hpp"
#include "core/parser.hpp"
#include "core/redact.hpp"

using namespace culprit;

namespace {
std::string R(std::string_view s) { return redacted(s); }
}  // namespace

TEST("redact: values next to secret-looking keys") {
    CHECK_EQ(R("login failed password=hunter2 user=ali"), "login failed password=[redacted] user=ali");
    CHECK_EQ(R("spring.datasource.password = s3cret!"), "spring.datasource.password = [redacted]");
    CHECK_EQ(R(R"({"user":"ali","password":"hunter2","note":"x"})"), R"({"user":"ali","password":"[redacted]","note":"x"})");
    CHECK_EQ(R(R"(body={\"client_secret\":\"abc123\"})"), R"(body={\"client_secret\":\"[redacted]\"})");
    CHECK_EQ(R("GET /cb?code=1&access_token=ya29.a0AfH6SM&state=x"), "GET /cb?code=1&access_token=[redacted]&state=x");
    CHECK_EQ(R("Server=db;Database=shop;User Id=sa;Password=P@ssw0rd;"), "Server=db;Database=shop;User Id=sa;Password=[redacted];");
    CHECK_EQ(R("api_key: 'abcdef'"), "api_key: '[redacted]'");
    CHECK_EQ(R("X-Api-Key: 9f8e7d6c5b4a"), "X-Api-Key: [redacted]");
    CHECK_EQ(R("Authorization: Bearer abc.def.ghi"), "Authorization: Bearer [redacted]");
    CHECK_EQ(R("authorization: Basic dXNlcjpwYXNz"), "authorization: Basic [redacted]");
    CHECK_EQ(R("Cookie: SESSION=abc123; theme=dark"), "Cookie: [redacted]");
    CHECK_EQ(R(":password => \"x1\""), ":password => \"[redacted]\"");
    CHECK_EQ(R("mysql --password=root123 -h db"), "mysql --password=[redacted] -h db");
}

TEST("redact: words that only look like keys are left alone") {
    for (const char* s : {"Invalid token: expired", "Bad credentials", "token_count=12 max_tokens=4096", "password=${DB_PASSWORD}",
                          "password=<hidden>", "password=[FILTERED]", "password: ****", "if (password == null) return",
                          "Token::new(x)", "PWD=/app OLDPWD=/", "csrf_token=null", "author=Mizal", "passwords match: false",
                          "token: invalid", "the secret: not found", "max_token=4096", "tokenizer=bpe",
                          // found in real logs (loghub): ids and objects, not secrets
                          "Processed session termination for sessionid: 0x14ede63a5a70002",
                          "Skipping AppWindowToken{df0798e token=Token{78af589 ActivityRecord{3b04890 u0 x t761}}}",
                          "Could not get event name for stream/token: com.apple.xpc.activity/4505: 132",
                          "Access denied for user 'kedai'@'172.18.0.4' (using password: YES)",
                          "Bad activity token: android.os.BinderProxy@3d2f1a"}) {
        CHECK_EQ(R(s), std::string(s));
    }
    // a weak key in prose needs a value that looks like a secret
    CHECK_EQ(R("Invalid token: eyJzdWIi0123"), "Invalid token: [redacted]");
}

TEST("redact: passwords in URLs") {
    CHECK_EQ(R("connecting to postgres://shop:hunter2@db:5432/shop"), "connecting to postgres://shop:[redacted]@db:5432/shop");
    CHECK_EQ(R("redis://:s3cr3t@cache:6379/0"), "redis://:[redacted]@cache:6379/0");
    CHECK_EQ(R("mongodb+srv://app:p%40ss@cluster0.x.mongodb.net/?retryWrites=true"),
             "mongodb+srv://app:[redacted]@cluster0.x.mongodb.net/?retryWrites=true");
    CHECK_EQ(R("amqp://guest:pa:ss@rabbit"), "amqp://guest:[redacted]@rabbit");
    CHECK_EQ(R("http://localhost:8080/api"), "http://localhost:8080/api");
    CHECK_EQ(R("git clone ssh://git@github.com/x/y"), "git clone ssh://git@github.com/x/y");
}

TEST("redact: things that look like keys") {
    CHECK_EQ(R("using key sk-ant-api03-AbCdEfGhIjKlMnOpQrStUv"), "using key [redacted]");
    CHECK_EQ(R("token ghp_0123456789abcdefghijABCDEFGHIJ0123 rejected"), "token [redacted] rejected");
    CHECK_EQ(R("AKIAIOSFODNN7EXAMPLE is not authorized"), "[redacted] is not authorized");
    CHECK_EQ(R("xoxb-1234567890-abcdefghij posted"), "[redacted] posted");
    CHECK_EQ(R("key=AIzaSyA-1234567890abcdefghijklmnopqrstu"), "key=[redacted]");
    CHECK_EQ(R("jwt eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.dozjgNryP4J3jVmNHl0w5N_XgL0n3I9PlFUP0THsR8U ok"),
             "jwt [redacted] ok");
    CHECK_EQ(R("sent with SG.abcdefghijklmnopqrstuv.ABCDEFGHIJKLMNOPQRSTUVWXYZ0123"), "sent with [redacted]");
    CHECK_EQ(R("stripe sk_live_51HxYzAbCdEf failed"), "stripe [redacted] failed");
    // not keys
    for (const char* s : {"task-1234567890abcdefghijklmnop done", "sk-learn 1.4", "AKIA is short", "ASIA/Kuala_Lumpur",
                          "the bearer of bad news", "eyJ short.x", "risk-score=12"}) {
        CHECK_EQ(R(s), std::string(s));
    }
}

TEST("redact: private keys") {
    CHECK_EQ(R("key:\n-----BEGIN RSA PRIVATE KEY-----\nMIIEow\nIBAAK\n-----END RSA PRIVATE KEY-----\ndone"),
             "key:\n[redacted private key]\ndone");
    CHECK_EQ(R("-----BEGIN PRIVATE KEY-----\nMIIEvQ (cut)"), "[redacted private key]");
    CHECK_EQ(R("-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----"), "-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----");
}

TEST("redact: email addresses keep their domain") {
    CHECK_EQ(R("E11000 duplicate key dup key: { email: \"ali.rahmat+shop@example.com\" }"),
             "E11000 duplicate key dup key: { email: \"[redacted]@example.com\" }");
    CHECK_EQ(R("mail to a@b.co.uk failed"), "mail to [redacted]@b.co.uk failed");
    for (const char* s : {"logo@2x.png", "lodash@4.17.21", "node_modules/@types/node", "com.example.Foo@6d06d69c", "user@localhost",
                          "image@sha256:abc", "@Override", "chunk@1.2.js"}) {
        CHECK_EQ(R(s), std::string(s));
    }
}

TEST("redact: card numbers keep the last four digits") {
    CHECK_EQ(R("charge 4111111111111111 declined"), "charge [card ending 1111] declined");
    CHECK_EQ(R("card 5500-0000-0000-0004 ok"), "card [card ending 0004] ok");
    CHECK_EQ(R("amex 3782 822463 10005"), "amex [card ending 0005]");
    CHECK_EQ(R("pan=4012888888881881"), "pan=[card ending 1881]");
    // not cards: timestamps, ids that fail the checksum, versions, phone numbers
    for (const char* s : {"epoch 1717171717171", "order 4111111111111112", "id=a4111111111111111", "v1.4111111111111111",
                          "+60 12-345 6789", "trace 4111111111111111111111", "4444444444444444", "1234 5678 9012 3456",
                          "2024-01-15 10:22:33.123"}) {
        CHECK_EQ(R(s), std::string(s));
    }
}

TEST("redact: counts, idempotence and the summary") {
    Redaction n;
    std::string s = "password=x1 to ali@example.com card 4111111111111111 key sk-ant-0123456789abcdefghijkl";
    CHECK_EQ(redact(s, &n), 4u);
    CHECK_EQ(n.secrets, 2u);
    CHECK_EQ(n.emails, 1u);
    CHECK_EQ(n.cards, 1u);
    std::string again = s;
    Redaction m;
    CHECK_EQ(redact(again, &m), 0u);
    CHECK_EQ(again, s);
    CHECK_EQ(redaction_text(n), "2 secrets, 1 email address and 1 card number");
    // the same value again isn't counted twice
    std::string twice = "password=x1 and again password=x1";
    Redaction t;
    CHECK_EQ(redact(twice, &t), 2u);
    CHECK_EQ(t.secrets, 1u);
    Redaction u = t;
    u += t;
    CHECK_EQ(u.secrets, 1u);
    CHECK_EQ(redaction_text(Redaction{1, 0, 0, {}}), "1 secret");
    CHECK_EQ(redaction_text(Redaction{0, 2, 0, {}}), "2 email addresses");
    CHECK_EQ(redaction_text(Redaction{}), "");
    RedactOptions code;
    code.key_values = false;
    code.emails = false;
    CHECK_EQ(redacted("password = read(); // ali@example.com", nullptr, code), "password = read(); // ali@example.com");
}

TEST("redact: long and hostile input") {
    // long lines, many separators and half-finished patterns must not be slow or crash
    std::string big(300000, 'a');
    for (size_t i = 0; i < big.size(); i += 97) big[i] = "=:@/-. \"'\\["[i % 11];
    std::string copy = big;
    redact(copy);
    std::string digits(100000, '4');
    redact(digits);
    CHECK_EQ(digits, std::string(100000, '4'));
    std::string open = "password=\"" + std::string(5000, 'x');
    CHECK_EQ(R(open), "password=\"[redacted]");
    for (const char* s : {"", "=", "password", "password=", "password:", "\"password\"", "://", "a://b:@c", "@", "x@", "@y.com",
                          "-----BEGIN ", "-----BEGIN PRIVATE KEY", "Bearer", "Bearer ", "eyJ", "SG.", "AKIA", "4", "\\"}) {
        std::string t = s;
        redact(t);
        CHECK_EQ(redacted(t), t);  // idempotent
    }
}

TEST("redact: a report masks what it quotes") {
    auto rules = std::make_shared<RuleSet>();
    std::vector<std::string> errors;
    rules->add(R"([[rule]]
id = "test.login"
title = "Login failed for {user}"
contains = ["login failed"]
regex = 'login failed for (\S+)'
captures = ["user"]
explain = "{user} could not log in."
)",
               "test", errors);
    CHECK(errors.empty());
    Analyzer a(rules);
    Parser parser;
    std::vector<Entry> entries;
    std::vector<std::string> lines = {"2024-05-01 10:00:00 ERROR login failed for ali@example.com password=hunter2",
                                      "2024-05-01 10:00:01 ERROR could not reach postgres://shop:hunter2@db/shop",
                                      "2024-05-01 10:00:02 ERROR charge 4111111111111111 declined"};
    for (const auto& l : lines) parser.feed(l, entries);
    parser.flush(entries);
    for (size_t i = 0; i < entries.size(); ++i) a.add(entries[i], static_cast<uint32_t>(i));
    Report r = a.report();
    redact_report(r);
    CHECK(r.redacted);
    CHECK_EQ(r.problems.size(), 1u);
    CHECK_EQ(r.problems[0].title(), "Login failed for [redacted]@example.com");
    CHECK(r.problems[0].message.find("hunter2") == std::string::npos);
    for (const auto& g : r.groups) {
        CHECK(g.title.find("hunter2") == std::string::npos);
        CHECK(g.title.find("4111111111111111") == std::string::npos);
    }
    CHECK(r.first_error_text.find("hunter2") == std::string::npos);
    // hunter2 is quoted twice (password= and the URL) but is one secret
    CHECK_EQ(r.redaction.secrets, 1u);
    CHECK_EQ(r.redaction.emails, 1u);
    CHECK_EQ(r.redaction.cards, 1u);
    size_t before = r.redaction.total();
    redact_report(r);
    CHECK_EQ(r.redaction.total(), before);
}
