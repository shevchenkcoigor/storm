#pragma once

/**
 * @file test_wide_sql_buffers_models.h
 * @brief Models whose SQL outgrows the fixed-size buffers the grammar used to write into
 *        (#727): the INSERT VALUES placeholders, the ON CONFLICT target, and the
 *        aggregate operand / ops list / GROUP BY / whole-statement buffers.
 *
 * Include AFTER `import storm;` and `import std;`.
 */

// clang-format off
// Generated column lists (#727): wide enough that each SQL fragment outgrows the fixed
// buffer it used to be written into. Kept out of clang-format so each member stays on one line.

// 200 non-key columns: the VALUES list (", ?" per column) is ~600 bytes, past the old
// 512-byte placeholder buffer, which cut it off after ~170 columns.
struct WideInsertRow {
    [[= storm::primary_assigned]] int id{};
    int c000{};
    int c001{};
    int c002{};
    int c003{};
    int c004{};
    int c005{};
    int c006{};
    int c007{};
    int c008{};
    int c009{};
    int c010{};
    int c011{};
    int c012{};
    int c013{};
    int c014{};
    int c015{};
    int c016{};
    int c017{};
    int c018{};
    int c019{};
    int c020{};
    int c021{};
    int c022{};
    int c023{};
    int c024{};
    int c025{};
    int c026{};
    int c027{};
    int c028{};
    int c029{};
    int c030{};
    int c031{};
    int c032{};
    int c033{};
    int c034{};
    int c035{};
    int c036{};
    int c037{};
    int c038{};
    int c039{};
    int c040{};
    int c041{};
    int c042{};
    int c043{};
    int c044{};
    int c045{};
    int c046{};
    int c047{};
    int c048{};
    int c049{};
    int c050{};
    int c051{};
    int c052{};
    int c053{};
    int c054{};
    int c055{};
    int c056{};
    int c057{};
    int c058{};
    int c059{};
    int c060{};
    int c061{};
    int c062{};
    int c063{};
    int c064{};
    int c065{};
    int c066{};
    int c067{};
    int c068{};
    int c069{};
    int c070{};
    int c071{};
    int c072{};
    int c073{};
    int c074{};
    int c075{};
    int c076{};
    int c077{};
    int c078{};
    int c079{};
    int c080{};
    int c081{};
    int c082{};
    int c083{};
    int c084{};
    int c085{};
    int c086{};
    int c087{};
    int c088{};
    int c089{};
    int c090{};
    int c091{};
    int c092{};
    int c093{};
    int c094{};
    int c095{};
    int c096{};
    int c097{};
    int c098{};
    int c099{};
    int c100{};
    int c101{};
    int c102{};
    int c103{};
    int c104{};
    int c105{};
    int c106{};
    int c107{};
    int c108{};
    int c109{};
    int c110{};
    int c111{};
    int c112{};
    int c113{};
    int c114{};
    int c115{};
    int c116{};
    int c117{};
    int c118{};
    int c119{};
    int c120{};
    int c121{};
    int c122{};
    int c123{};
    int c124{};
    int c125{};
    int c126{};
    int c127{};
    int c128{};
    int c129{};
    int c130{};
    int c131{};
    int c132{};
    int c133{};
    int c134{};
    int c135{};
    int c136{};
    int c137{};
    int c138{};
    int c139{};
    int c140{};
    int c141{};
    int c142{};
    int c143{};
    int c144{};
    int c145{};
    int c146{};
    int c147{};
    int c148{};
    int c149{};
    int c150{};
    int c151{};
    int c152{};
    int c153{};
    int c154{};
    int c155{};
    int c156{};
    int c157{};
    int c158{};
    int c159{};
    int c160{};
    int c161{};
    int c162{};
    int c163{};
    int c164{};
    int c165{};
    int c166{};
    int c167{};
    int c168{};
    int c169{};
    int c170{};
    int c171{};
    int c172{};
    int c173{};
    int c174{};
    int c175{};
    int c176{};
    int c177{};
    int c178{};
    int c179{};
    int c180{};
    int c181{};
    int c182{};
    int c183{};
    int c184{};
    int c185{};
    int c186{};
    int c187{};
    int c188{};
    int c189{};
    int c190{};
    int c191{};
    int c192{};
    int c193{};
    int c194{};
    int c195{};
    int c196{};
    int c197{};
    int c198{};
    int c199{};
};

// Nine 63-byte key columns under one UNIQUE index: the conflict target
// "(<k00>, ..., <k08>)" is ~600 bytes, past the old 512-byte buffer.
struct LongConflictKey {
    [[= storm::primary]] int id{};
    int conflict_target_column_padded_to_the_postgresql_identifier_ky00{};
    int conflict_target_column_padded_to_the_postgresql_identifier_ky01{};
    int conflict_target_column_padded_to_the_postgresql_identifier_ky02{};
    int conflict_target_column_padded_to_the_postgresql_identifier_ky03{};
    int conflict_target_column_padded_to_the_postgresql_identifier_ky04{};
    int conflict_target_column_padded_to_the_postgresql_identifier_ky05{};
    int conflict_target_column_padded_to_the_postgresql_identifier_ky06{};
    int conflict_target_column_padded_to_the_postgresql_identifier_ky07{};
    int conflict_target_column_padded_to_the_postgresql_identifier_ky08{};
    int payload{};

    using storm_indexes = std::tuple<storm::UniqueIndex<
            ^^LongConflictKey::conflict_target_column_padded_to_the_postgresql_identifier_ky00,
            ^^LongConflictKey::conflict_target_column_padded_to_the_postgresql_identifier_ky01,
            ^^LongConflictKey::conflict_target_column_padded_to_the_postgresql_identifier_ky02,
            ^^LongConflictKey::conflict_target_column_padded_to_the_postgresql_identifier_ky03,
            ^^LongConflictKey::conflict_target_column_padded_to_the_postgresql_identifier_ky04,
            ^^LongConflictKey::conflict_target_column_padded_to_the_postgresql_identifier_ky05,
            ^^LongConflictKey::conflict_target_column_padded_to_the_postgresql_identifier_ky06,
            ^^LongConflictKey::conflict_target_column_padded_to_the_postgresql_identifier_ky07,
            ^^LongConflictKey::conflict_target_column_padded_to_the_postgresql_identifier_ky08>>;
};

// 22 63-byte operand columns: SUM(<a00> + ... + <a21>) is ~1500 bytes (old single-op
// buffer: 512), four such ops are ~6000 (old ops list: 1024, old whole statement: 4096),
// and GROUP BY over the first nine is ~600 (old GROUP BY list: 512).
struct WideAggregateRow {
    [[= storm::primary]] int id{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_00{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_01{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_02{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_03{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_04{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_05{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_06{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_07{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_08{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_09{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_10{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_11{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_12{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_13{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_14{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_15{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_16{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_17{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_18{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_19{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_20{};
    int aggregate_operand_column_padded_to_the_postgresql_identifier_21{};
};
// clang-format on

namespace fields {
inline constexpr auto WideInsertRow = storm::fields_of<::WideInsertRow>;
inline constexpr auto LongConflictKey = storm::fields_of<::LongConflictKey>;
inline constexpr auto WideAggregateRow = storm::fields_of<::WideAggregateRow>;
} // namespace fields
