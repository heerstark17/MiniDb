string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef test_id)
set(test_dir "${CMAKE_CURRENT_BINARY_DIR}/sql-cli-${test_id}")
file(MAKE_DIRECTORY "${test_dir}")
set(database "${test_dir}/catalog.db")

file(WRITE "${test_dir}/first.sql" [=[
CREATE TABLE users (id INT32, name VARCHAR, UNIQUE INDEX users_id (id));
INSERT INTO users VALUES (5, 'O''Brien; Jr');
INSERT INTO users VALUES (7, 'Asha');
UPDATE users SET id = 9 WHERE id = 5;
DELETE FROM users WHERE id = 7;
SELECT name, id FROM users WHERE id >= 0;
.exit
]=])
execute_process(COMMAND "${cli}" "${database}" 1 INPUT_FILE "${test_dir}/first.sql"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
if(NOT status STREQUAL "0" OR NOT output STREQUAL
    "OK (0 affected)\nOK (1 affected)\nOK (1 affected)\nOK (1 affected)\nOK (1 affected)\nname\tid\nO'Brien; Jr\t9\n")
    message(FATAL_ERROR "Unexpected create session (${status}): ${output}${errors}")
endif()

file(WRITE "${test_dir}/reopen.sql" [=[
SELECT id, name FROM users WHERE id = 9;
DELETE FROM users;
SELECT id FROM users WHERE id = 7;
]=])
execute_process(COMMAND "${cli}" "${database}" 2 INPUT_FILE "${test_dir}/reopen.sql"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
if(NOT status STREQUAL "1" OR NOT output STREQUAL "id\tname\n9\tO'Brien; Jr\nid\n" OR
    NOT errors MATCHES "Line 2: SQL byte [0-9]+: expected WHERE")
    message(FATAL_ERROR "Unexpected reopen session (${status}): ${output}${errors}")
endif()

file(WRITE "${test_dir}/transactions.sql" [=[
BEGIN;
INSERT INTO users VALUES (11, 'discarded');
ROLLBACK;
BEGIN;
UPDATE users SET id = 12 WHERE id = 9;
COMMIT;
BEGIN;
DELETE FROM users WHERE id = 12;
.exit
]=])
execute_process(COMMAND "${cli}" "${database}" 1 INPUT_FILE "${test_dir}/transactions.sql"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
if(NOT status STREQUAL "0")
    message(FATAL_ERROR "Transactions failed: ${output}${errors}")
endif()
file(WRITE "${test_dir}/verify.sql" "SELECT id FROM users WHERE id > 0;\n")
execute_process(COMMAND "${cli}" "${database}" 1 INPUT_FILE "${test_dir}/verify.sql"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
if(NOT status STREQUAL "0" OR NOT output STREQUAL "id\n12\n" OR EXISTS "${database}.wal")
    message(FATAL_ERROR "Transaction restart failed: ${output}${errors}")
endif()

file(REMOVE_RECURSE "${test_dir}")
