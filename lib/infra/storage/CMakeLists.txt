aw_smlq_sfw__add_domain(storage
    SOURCES
        src/database.cpp
        src/history_export_parser.cpp
        src/history_importer.cpp
        src/sqlite_attitude_store.cpp
        src/sqlite_audit_store.cpp
        src/sqlite_deferred_turn_store.cpp
        src/migrator.cpp
        src/sqlite_backup.cpp
        src/sqlite_memory_store.cpp
        src/sqlite_mood_store.cpp
        src/sqlite_note_store.cpp
        src/sqlite_personality_store.cpp
        src/sqlite_provider_usage.cpp
        src/sqlite_memory_store_factory.cpp
        src/sqlite_web_store.cpp
        src/storage_time.cpp
        src/turn_trace_store.cpp
    TEST_SOURCES
        tests/attitude_store_test.cpp
        tests/audit_store_test.cpp
        tests/backup_test.cpp
        tests/deferred_store_test.cpp
        tests/history_import_test.cpp
        tests/media_store_test.cpp
        tests/mood_store_test.cpp
        tests/notes_store_test.cpp
        tests/personality_store_test.cpp
        tests/provider_usage_test.cpp
        tests/storage_test.cpp
        tests/turn_trace_test.cpp
        tests/web_store_test.cpp
    DEPS
        smlq_sfw::core
        smlq_sfw::sha256
    PRIVATE_DEPS
        smlq_sfw::telemetry
        smlq_sfw::platform
        SQLite::SQLite3
        nlohmann_json::nlohmann_json
        fmt::fmt
)

# A Telegram export is a file from outside the process, and parse_export() reads it whole. The target exists only under
# SMLQ_FUZZ (the clang-22-libstdcxx-fuzz preset); see docs/FUZZING.md.
aw_smlq_sfw__add_fuzz_target(storage export
    SOURCE tests/fuzz/export_fuzz.cpp
    CORPUS tests/fuzz/corpus/export
    DEPS smlq_sfw::telemetry
)
