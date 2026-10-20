#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include <boost/test/unit_test.hpp>
#pragma GCC diagnostic pop

#include <eosio/chain/exceptions.hpp>
#include <eosio/chain/resource_limits.hpp>
#include <eosio/chain/resource_limits_private.hpp>
#include <eosio/chain/global_property_object.hpp>
#include <eosio/chain/account_object.hpp>
#include <eosio/chain/contract_table_objects.hpp>
#include <eosio/chain/protocol_state_object.hpp>
#include <eosio/chain/whitelisted_intrinsics.hpp>
#include <eosio/chain/ultra_consensus.hpp>
#include <eosio/chain/transaction_context.hpp>
#include <eosio/chain/snapshot.hpp>
#include <eosio/testing/tester.hpp>

#include <fc/exception/exception.hpp>
#include <fc/variant_object.hpp>
#include <fc/io/raw.hpp>

using namespace eosio::chain;
using namespace eosio::testing;

#include <snapshot_tester.hpp>

namespace {
   struct ultra_mode_guard {
      bool prev;
      ultra_mode_guard(bool enable = true) : prev(ultra::is_ultra_mode()) {
         ultra::set_ultra_mode(enable);
      }
      ~ultra_mode_guard() {
         ultra::set_ultra_mode(prev);
      }
   };
}

BOOST_AUTO_TEST_SUITE(ultra_consensus_tests)

BOOST_AUTO_TEST_CASE(ultra_mode_toggle_and_chain_config_serialization) { try {
   // Standard mode: chain_config_v0 does not serialize ultra_veto_enabled
   ultra::set_ultra_mode(false);
   chain_config_v0 cfg_std = genesis_state().initial_configuration;
   cfg_std.max_block_net_usage = 1048576;
   cfg_std.ultra_veto_enabled = 1;
   auto packed_std = fc::raw::pack(cfg_std);

   {
      ultra_mode_guard guard(true);
      BOOST_REQUIRE(ultra::is_ultra_mode());

      chain_config_v0 cfg_ultra = genesis_state().initial_configuration;
      cfg_ultra.max_block_net_usage = 1048576;
      cfg_ultra.ultra_veto_enabled = 1;
      auto packed_ultra = fc::raw::pack(cfg_ultra);

      // Ultra mode packs 1 additional byte for ultra_veto_enabled
      BOOST_CHECK_EQUAL(packed_ultra.size(), packed_std.size() + 1);

      auto unpacked_ultra = fc::raw::unpack<chain_config_v0>(packed_ultra);
      BOOST_CHECK_EQUAL(unpacked_ultra.ultra_veto_enabled, 1u);
      BOOST_CHECK_EQUAL(unpacked_ultra.max_block_net_usage, 1048576u);

      genesis_state gs;
      BOOST_CHECK_EQUAL(gs.initial_configuration.max_transaction_net_usage, 786432u);
      BOOST_CHECK_EQUAL(gs.initial_configuration.ultra_veto_enabled, 1u);
   }

   BOOST_REQUIRE(!ultra::is_ultra_mode());
} FC_LOG_AND_RETHROW() }

BOOST_AUTO_TEST_CASE(ultra_protocol_features_and_genesis_test) { try {
   ultra_mode_guard guard(true);

   tester chain(setup_policy::preactivate_feature_and_new_bios);
   const auto& pfm = chain.control->get_protocol_feature_manager();

   auto d_assert = pfm.get_builtin_digest(builtin_protocol_feature_t::assert_code_name_what_message);
   auto d_defer  = pfm.get_builtin_digest(builtin_protocol_feature_t::disable_deferred);
   auto d_bill   = pfm.get_builtin_digest(builtin_protocol_feature_t::bill_failed_transactions);
   auto d_sep    = pfm.get_builtin_digest(builtin_protocol_feature_t::separate_usage_billing);

   BOOST_REQUIRE(d_assert.has_value());
   BOOST_REQUIRE(d_defer.has_value());
   BOOST_REQUIRE(d_bill.has_value());
   BOOST_REQUIRE(d_sep.has_value());

   chain.preactivate_builtin_protocol_features({
      builtin_protocol_feature_t::assert_code_name_what_message,
      builtin_protocol_feature_t::disable_deferred,
      builtin_protocol_feature_t::bill_failed_transactions,
      builtin_protocol_feature_t::separate_usage_billing
   });
   chain.produce_block();

   BOOST_CHECK(chain.control->is_builtin_activated(builtin_protocol_feature_t::assert_code_name_what_message));
   BOOST_CHECK(chain.control->is_builtin_activated(builtin_protocol_feature_t::disable_deferred));
   BOOST_CHECK(chain.control->is_builtin_activated(builtin_protocol_feature_t::bill_failed_transactions));
   BOOST_CHECK(chain.control->is_builtin_activated(builtin_protocol_feature_t::separate_usage_billing));

   // Verify genesis protocol_state_object has Ultra intrinsics whitelisted
   const auto& pso = chain.control->db().get<protocol_state_object>();
   BOOST_CHECK(is_intrinsic_whitelisted(pso.whitelisted_intrinsics, "get_account_power_usage"));
   BOOST_CHECK(is_intrinsic_whitelisted(pso.whitelisted_intrinsics, "set_tx_ranking_algorithm"));
   BOOST_CHECK(is_intrinsic_whitelisted(pso.whitelisted_intrinsics, "string_to_public_key"));
   BOOST_CHECK(is_intrinsic_whitelisted(pso.whitelisted_intrinsics, "eosio_assert_code_name_what_message"));
} FC_LOG_AND_RETHROW() }

BOOST_AUTO_TEST_CASE(ultra_free_actions_and_ram_sponsor_test) { try {
   ultra_mode_guard guard(true);

   tester chain(setup_policy::preactivate_feature_and_new_bios);
   int64_t eosio_ram_before = chain.control->get_resource_limits_manager().get_account_ram_usage("eosio"_n);
   chain.create_accounts({"eosio.ram"_n, "alice"_n});
   chain.produce_block();

   // In Ultra mode without defaulttier/ramsponsor tables yet, overhead_per_account_ram_bytes is billed to creator (eosio)
   int64_t eosio_ram_after = chain.control->get_resource_limits_manager().get_account_ram_usage("eosio"_n);
   BOOST_CHECK_GE(eosio_ram_after - eosio_ram_before, static_cast<int64_t>(2 * config::overhead_per_account_ram_bytes));

   // Test do_permission_payment_assignment with tier limits
   auto& db = const_cast<chainbase::database&>(chain.control->db());
   const auto& alice_fa = db.create<account_free_actions_object>([&](auto& a) {
      a.name = "alice"_n;
   });
   free_actions_tier_limits limits;
   limits.max_free_permission_objects = 2;
   limits.max_free_shared_keys = 2;
   limits.max_free_permission_levels = 2;
   limits.max_free_waits = 2;
   limits.max_free_permission_link_objects = 2;

   authority_diff diff;
   diff.permission_objects = 2;
   diff.shared_keys = {40, 40};
   int64_t user_delta = 0;
   int64_t ultra_delta = 0;
   db.modify(alice_fa, [&](auto& a) {
      ultra::do_permission_payment_assignment(a, limits, diff, true, user_delta, ultra_delta);
   });
   BOOST_CHECK_EQUAL(alice_fa.permission_object.ultra_count, 2u);
   BOOST_CHECK_EQUAL(alice_fa.shared_key.ultra_count, 2u);
   BOOST_CHECK_EQUAL(user_delta, 0);
   BOOST_CHECK_GT(ultra_delta, 0);
} FC_LOG_AND_RETHROW() }

BOOST_AUTO_TEST_CASE(ultra_payer_permission_and_tx_ranking_test) { try {
   ultra_mode_guard guard(true);

   transaction trx;
   action act;
   act.account = "eosio.token"_n;
   act.name = "transfer"_n;
   act.authorization = {
      permission_level{"alice"_n, "active"_n},
      permission_level{"sponsor"_n, "payer"_n}
   };
   trx.actions.push_back(act);

   // In Ultra mode, get_payer finds trailing "payer"_n and first_authorizer returns the payer
   BOOST_CHECK_EQUAL(trx.get_payer(), "sponsor"_n);
   BOOST_CHECK_EQUAL(trx.first_authorizer(), "sponsor"_n);

   tester chain(setup_policy::none);
   auto& rlm = chain.control->get_mutable_resource_limits_manager();
   rlm.set_tx_ranking_algorithm(1);
   BOOST_CHECK_THROW(rlm.set_tx_ranking_algorithm(2), ultra_tx_queue_ranking_exception);
} FC_LOG_AND_RETHROW() }

BOOST_AUTO_TEST_CASE(ultra_wasm_intrinsics_and_disable_deferred_test) { try {
   ultra_mode_guard guard(true);

   tester chain(setup_policy::preactivate_feature_and_new_bios);
   chain.preactivate_builtin_protocol_features({
      builtin_protocol_feature_t::assert_code_name_what_message,
      builtin_protocol_feature_t::disable_deferred
   });
   chain.produce_block();

   chain.create_accounts({"eosio.ram"_n, "tester"_n});
   chain.produce_block();

   static const char* ultra_intrinsics_wast = R"=====(
   (module
      (import "env" "eosio_assert_code_name_what_message" (func $eosio_assert_code_name_what_message (param i32 i64 i32 i32 i32)))
      (import "env" "string_to_public_key" (func $string_to_public_key (param i32 i32 i32 i32) (result i32)))
      (import "env" "cancel_deferred" (func $cancel_deferred (param i32) (result i32)))
      (memory 1)
      (data (i32.const 16) "UOS_ERR")
      (data (i32.const 32) "ns::my_custom_error")
      (data (i32.const 64) "")
      (data (i32.const 128) "EOS6MRyAjQq8ud7hVNYcfnVPJqcVpscN5So8BhtHuGYqET5GDW5CV\00trailing_garbage")
      (func (export "apply") (param $receiver i64) (param $code i64) (param $action i64)
         (if (i64.eq (get_local $action) (i64.const 1))
            (then
               ;; test string_to_public_key with exact 53-byte length AND 64-byte null-terminated buffer
               (drop (call $string_to_public_key (i32.const 128) (i32.const 53) (i32.const 256) (i32.const 34)))
               (drop (call $string_to_public_key (i32.const 128) (i32.const 64) (i32.const 300) (i32.const 34)))
            )
         )
         (if (i64.eq (get_local $action) (i64.const 2))
            (then
               ;; test eosio_assert_code_name_what_message failing with code 42
               (call $eosio_assert_code_name_what_message (i32.const 0) (i64.const 42) (i32.const 16) (i32.const 32) (i32.const 64))
            )
         )
         (if (i64.eq (get_local $action) (i64.const 3))
            (then
               ;; test cancel_deferred disabled
               (drop (call $cancel_deferred (i32.const 256)))
            )
         )
      )
   )
   )=====";

   chain.set_code("tester"_n, ultra_intrinsics_wast);
   chain.produce_block();

   // Action 1: string_to_public_key succeeds for both exact length and null-terminated buffer with trailing bytes
   {
      signed_transaction trx;
      trx.actions.emplace_back(vector<permission_level>{{"tester"_n, config::active_name}}, "tester"_n, name(1), bytes{});
      chain.set_transaction_headers(trx);
      trx.sign(chain.get_private_key("tester"_n, "active"), chain.control->get_chain_id());
      chain.push_transaction(trx);
   }

   // Action 2: eosio_assert_code_name_what_message formats what ("ns::my_custom_error" -> "my custom error") and sets code 42
   {
      signed_transaction trx;
      trx.actions.emplace_back(vector<permission_level>{{"tester"_n, config::active_name}}, "tester"_n, name(2), bytes{});
      chain.set_transaction_headers(trx);
      trx.sign(chain.get_private_key("tester"_n, "active"), chain.control->get_chain_id());
      BOOST_CHECK_EXCEPTION(chain.push_transaction(trx), eosio_assert_code_name_what_message_exception, [](const eosio_assert_code_name_what_message_exception& e) {
         return e.code() == 42 && e.error_code == 42u && std::string(e.name()) == "UOS_ERR" && std::string(e.what()) == "my custom error";
      });
   }

   // Action 3: cancel_deferred throws ultra_disallowed_deferred_transaction_intrinsic (4050000)
   {
      signed_transaction trx;
      trx.actions.emplace_back(vector<permission_level>{{"tester"_n, config::active_name}}, "tester"_n, name(3), bytes{});
      chain.set_transaction_headers(trx);
      trx.sign(chain.get_private_key("tester"_n, "active"), chain.control->get_chain_id());
      BOOST_CHECK_THROW(chain.push_transaction(trx), ultra_disallowed_deferred_transaction_intrinsic);
   }

   // Delayed transaction throws ultra_disable_deferred_transactions_exception (4050001) when disable_deferred is active
   {
      signed_transaction trx;
      trx.actions.emplace_back(vector<permission_level>{{"tester"_n, config::active_name}}, "tester"_n, name(1), bytes{});
      chain.set_transaction_headers(trx, 60, 5); // delay_sec = 5
      trx.sign(chain.get_private_key("tester"_n, "active"), chain.control->get_chain_id());
      BOOST_CHECK_THROW(chain.push_transaction(trx), ultra_disable_deferred_transactions_exception);
   }

   // transaction_context::init_for_deferred_trx also throws ultra_disable_deferred_transactions_exception (4050001)
   {
      signed_transaction trx;
      trx.actions.emplace_back(vector<permission_level>{{"tester"_n, config::active_name}}, "tester"_n, name(1), bytes{});
      chain.set_transaction_headers(trx);
      packed_transaction ptrx(std::move(trx));
      platform_timer ptimer;
      transaction_checktime_timer timer(ptimer);
      transaction_context trx_ctx(*chain.control, ptrx, ptrx.id(), std::move(timer), action_digests_t::store_which_t::legacy,
                                  fc::time_point::now(), transaction_metadata::trx_type::scheduled, transaction_receipt_header::executed);
      BOOST_CHECK_THROW(trx_ctx.init_for_deferred_trx(chain.control->pending_block_time()), ultra_disable_deferred_transactions_exception);
   }
} FC_LOG_AND_RETHROW() }

BOOST_AUTO_TEST_CASE(ultra_proportional_block_resources_test) { try {
   ultra_mode_guard guard(true);

   chain_config_v0 cfg = genesis_state().initial_configuration;
   cfg.max_transaction_net_usage = config::default_max_transaction_net_usage; // 524288 (0.5 of 1048576) vs max_transaction_cpu_usage = 150000 (0.75 of 200000)
   BOOST_CHECK_THROW(cfg.validate(), action_validate_exception);

   cfg.make_proportional_block_resources();
   BOOST_CHECK_EQUAL(cfg.max_transaction_net_usage, 786432u);
   BOOST_CHECK_NO_THROW(cfg.validate());
} FC_LOG_AND_RETHROW() }

BOOST_AUTO_TEST_CASE(ultra_snapshot_roundtrip_test) { try {
   ultra_mode_guard guard(true);

   tester chain1(setup_policy::preactivate_feature_and_new_bios);
   chain1.create_accounts({"eosio.ram"_n, "bob"_n});
   const_cast<chainbase::database&>(chain1.control->db()).create<account_free_actions_object>([&](auto& a) {
      a.name = "bob"_n;
      a.permission_object.ultra_count = 2;
      a.permission_object.ultra_size = 256;
   });
   chain1.produce_block();
   chain1.control->abort_block();

   auto snap_stream = std::make_shared<std::stringstream>();
   {
      auto writer = std::make_shared<ostream_snapshot_writer>(*snap_stream);
      chain1.control->write_snapshot(writer);
      writer->finalize();
   }

   snap_stream->seekg(0);
   auto reader = std::make_shared<istream_snapshot_reader>(*snap_stream);

   snapshotted_tester chain2(chain1.get_config(), reader, 1);
   const auto* bob_fa = chain2.control->db().find<account_free_actions_object, by_name>("bob"_n);
   BOOST_REQUIRE(bob_fa != nullptr);
   BOOST_CHECK_EQUAL(bob_fa->permission_object.ultra_count, 2u);
   BOOST_CHECK_EQUAL(bob_fa->permission_object.ultra_size, 256u);
} FC_LOG_AND_RETHROW() }

BOOST_AUTO_TEST_CASE(ultra_kyc_blacklist_predicate_and_failed_billing_test) { try {
   ultra_mode_guard guard(true);

   tester chain(setup_policy::preactivate_feature_and_new_bios);
   chain.preactivate_builtin_protocol_features({
      builtin_protocol_feature_t::bill_failed_transactions
   });
   chain.produce_block();

   chain.create_accounts({"eosio.kyc"_n, "ultra.app"_n, "badactor"_n, "user1"_n, "sponsor"_n, "predcontract"_n});
   chain.produce_block();

   auto& db = const_cast<chainbase::database&>(chain.control->db());

   // 1. Blacklist check (blcklstultra table on eosio)
   const auto& bl_tid = db.create<table_id_object>([&](auto& t) {
      t.code = config::system_account_name;
      t.scope = config::system_account_name;
      t.table = ultra::blcklstultra_table;
      t.payer = config::system_account_name;
   });
   db.create<key_value_object>([&](auto& kv) {
      kv.t_id = bl_tid.id;
      kv.primary_key = "badactor"_n.to_uint64_t();
      kv.payer = config::system_account_name;
      struct { uint64_t acct; uint32_t level; } row{"badactor"_n.to_uint64_t(), 2u};
      kv.value.assign(reinterpret_cast<const char*>(&row), sizeof(row));
   });

   flat_set<account_name> actors_bad{"badactor"_n};
   BOOST_CHECK_THROW(ultra::check_account_blacklist_greylist_ultra(*chain.control, actors_bad), ultra_blacklist_exception);

   flat_set<account_name> actors_good{"user1"_n};
   BOOST_CHECK_NO_THROW(ultra::check_account_blacklist_greylist_ultra(*chain.control, actors_good));

   // 2. KYC condition check
   static const char* noop_wast = R"=====(
   (module
      (func (export "apply") (param i64 i64 i64))
   )
   )=====";
   chain.set_code("predcontract"_n, noop_wast);
   chain.set_code("eosio.kyc"_n, noop_wast);
   chain.produce_block();

   const auto& kycstate_tid = db.create<table_id_object>([&](auto& t) {
      t.code = ultra::eosio_kyc_account;
      t.scope = ultra::eosio_kyc_account;
      t.table = name{0x87900c64d9500000ULL}; // "kycstate"_n
      t.payer = ultra::eosio_kyc_account;
   });
   db.create<key_value_object>([&](auto& kv) {
      kv.t_id = kycstate_tid.id;
      kv.primary_key = 0x87900c64d9500000ULL;
      kv.payer = ultra::eosio_kyc_account;
      uint8_t enabled = 1;
      kv.value.assign(reinterpret_cast<const char*>(&enabled), 1);
   });

   // Exception accounts (eosio.*, ultra.*) bypass KYC
   BOOST_CHECK_NO_THROW(ultra::validate_kyc_condition("eosio.kyc"_n, db));
   BOOST_CHECK_NO_THROW(ultra::validate_kyc_condition("ultra.app"_n, db));
   // Non-KYC user fails until added to kyc table
   BOOST_CHECK_THROW(ultra::validate_kyc_condition("user1"_n, db), action_validate_exception);

   const auto& kyc_tid = db.create<table_id_object>([&](auto& t) {
      t.code = ultra::eosio_kyc_account;
      t.scope = "user1"_n;
      t.table = name{0x8790000000000000ULL}; // "kyc"_n
      t.payer = ultra::eosio_kyc_account;
   });
   db.create<key_value_object>([&](auto& kv) {
      kv.t_id = kyc_tid.id;
      kv.primary_key = "user1"_n.to_uint64_t();
      kv.payer = ultra::eosio_kyc_account;
      uint64_t u = "user1"_n.to_uint64_t();
      kv.value.assign(reinterpret_cast<const char*>(&u), sizeof(u));
   });
   BOOST_CHECK_NO_THROW(ultra::validate_kyc_condition("user1"_n, db));

   // 3. Payer predicate lookup (code = "eosio"_n, scope = contract for paycntactid; code = "eosio"_n, scope = payer for payerpred)
   const auto& cnt_tid = db.create<table_id_object>([&](auto& t) {
      t.code = config::system_account_name;
      t.scope = "ultra.app"_n;
      t.table = ultra::paycntactid_table;
      t.payer = config::system_account_name;
   });
   db.create<key_value_object>([&](auto& kv) {
      kv.t_id = cnt_tid.id;
      kv.primary_key = "transfer"_n.to_uint64_t();
      kv.payer = config::system_account_name;
      payer_contract_action_id row{"transfer"_n, 10};
      auto packed = fc::raw::pack(row);
      kv.value.assign(packed.data(), packed.size());
   });
   const auto& pred_tid = db.create<table_id_object>([&](auto& t) {
      t.code = config::system_account_name;
      t.scope = "sponsor"_n;
      t.table = ultra::payerpred_table;
      t.payer = config::system_account_name;
   });
   db.create<key_value_object>([&](auto& kv) {
      kv.t_id = pred_tid.id;
      kv.primary_key = 10;
      kv.payer = config::system_account_name;
      payer_predicate row{10, 50000, "predcontract"_n, "checktx"_n};
      auto packed = fc::raw::pack(row);
      kv.value.assign(packed.data(), packed.size());
   });

   account_name pred_contract;
   action_name pred_act;
   uint64_t max_cpu = 0;
   BOOST_CHECK(ultra::find_payer_predicate(db, "sponsor"_n, "ultra.app"_n, "transfer"_n, pred_contract, pred_act, max_cpu));
   BOOST_CHECK_EQUAL(pred_contract, "predcontract"_n);
   BOOST_CHECK_EQUAL(pred_act, "checktx"_n);
   BOOST_CHECK_EQUAL(max_cpu, 50000u);
   BOOST_CHECK(!ultra::find_payer_predicate(db, "sponsor"_n, "ultra.app"_n, "issue"_n, pred_contract, pred_act, max_cpu));

   // End-to-end @payer transaction execution with predicate contract (signed only by user1, sponsored by sponsor@payer)
   chain.set_code("ultra.app"_n, noop_wast);
   chain.produce_block();

   // Allowed action ("ultra.app"::"transfer") executes predicate ("predcontract"::"checktx") then main action
   {
      signed_transaction trx;
      action act;
      act.account = "ultra.app"_n;
      act.name = "transfer"_n;
      act.authorization = {{"user1"_n, config::active_name}, {"sponsor"_n, "payer"_n}};
      trx.actions.push_back(act);
      chain.set_transaction_headers(trx);
      trx.sign(chain.get_private_key("user1"_n, "active"), chain.control->get_chain_id());
      auto trace = chain.push_transaction(trx);
      BOOST_REQUIRE_EQUAL(trace->action_traces.size(), 2u);
      BOOST_CHECK_EQUAL(trace->action_traces[0].act.account, "predcontract"_n);
      BOOST_CHECK_EQUAL(trace->action_traces[0].act.name, "checktx"_n);
      BOOST_CHECK_EQUAL(trace->action_traces[1].act.account, "ultra.app"_n);
      BOOST_CHECK_EQUAL(trace->action_traces[1].act.name, "transfer"_n);
   }

   // Disallowed action ("ultra.app"::"issue" not in paycntactid) throws ultra_predicate_system_predicate_action_not_allowed_exception
   {
      signed_transaction trx;
      action act;
      act.account = "ultra.app"_n;
      act.name = "issue"_n;
      act.authorization = {{"user1"_n, config::active_name}, {"sponsor"_n, "payer"_n}};
      trx.actions.push_back(act);
      chain.set_transaction_headers(trx);
      trx.sign(chain.get_private_key("user1"_n, "active"), chain.control->get_chain_id());
      BOOST_CHECK_THROW(chain.push_transaction(trx), ultra_predicate_system_predicate_action_not_allowed_exception);
   }

   // 4. Failed transaction billing (table "billing.cfg"_n on "eosio"_n)
   const auto& bill_tid = db.create<table_id_object>([&](auto& t) {
      t.code = config::system_account_name;
      t.scope = config::system_account_name;
      t.table = ultra::billingcfg_table;
      t.payer = config::system_account_name;
   });
   db.create<key_value_object>([&](auto& kv) {
      kv.t_id = bill_tid.id;
      kv.primary_key = ultra::billingcfg_table.to_uint64_t();
      kv.payer = config::system_account_name;
      controller::billing_cfg cfg;
      cfg.on = true;
      cfg.hard_failure_codes = {
         static_cast<uint32_t>(eosio_assert_message_exception::code_value),
         static_cast<uint32_t>(eosio_assert_code_exception::code_value)
      };
      cfg.soft_failure_codes = {
         static_cast<uint32_t>(deadline_exception::code_value)
      };
      auto packed = fc::raw::pack(cfg);
      kv.value.assign(packed.data(), packed.size());
   });

   bool is_hard_fail = false;
   eosio_assert_message_exception assert_ex(FC_LOG_MESSAGE(error, "assertion failed"));
   BOOST_CHECK(ultra::is_failed_transaction_billable(*chain.control, assert_ex, true, is_hard_fail));
   BOOST_CHECK(is_hard_fail);

   deadline_exception deadline_ex(FC_LOG_MESSAGE(error, "deadline exceeded"));
   BOOST_CHECK(ultra::is_failed_transaction_billable(*chain.control, deadline_ex, true, is_hard_fail));
   BOOST_CHECK(!is_hard_fail);
   BOOST_CHECK(!ultra::is_failed_transaction_billable(*chain.control, deadline_ex, false, is_hard_fail));

   tx_cpu_usage_exceeded cpu_ex(FC_LOG_MESSAGE(error, "tx cpu exceeded"));
   BOOST_CHECK(!ultra::is_failed_transaction_billable(*chain.control, cpu_ex, true, is_hard_fail));

   // End-to-end failed transaction billing via push_transaction
   static const char* fail_wast = R"=====(
   (module
      (import "env" "eosio_assert" (func $eosio_assert (param i32 i32)))
      (memory 1)
      (data (i32.const 16) "boom")
      (func (export "apply") (param i64 i64 i64)
         (call $eosio_assert (i32.const 0) (i32.const 16))
      )
   )
   )=====";
   chain.set_code("ultra.app"_n, fail_wast);
   chain.produce_block();

   {
      signed_transaction trx;
      trx.actions.emplace_back(vector<permission_level>{{"user1"_n, config::active_name}}, "ultra.app"_n, "failact"_n, bytes{});
      chain.set_transaction_headers(trx);
      trx.sign(chain.get_private_key("user1"_n, "active"), chain.control->get_chain_id());
      auto ptrx = std::make_shared<packed_transaction>(std::move(trx));
      auto fut = transaction_metadata::start_recover_keys(ptrx, chain.control->get_thread_pool(), chain.control->get_chain_id(), fc::microseconds::maximum(), transaction_metadata::trx_type::input);
      auto trx_meta = fut.get();

      auto trace = chain.control->push_transaction(trx_meta, fc::time_point::maximum(), fc::microseconds::maximum(), 0, false, 0);
      BOOST_REQUIRE(trace->receipt.has_value());
      BOOST_CHECK_EQUAL(static_cast<uint8_t>(trace->receipt->status), static_cast<uint8_t>(transaction_receipt_header::hard_fail));
      BOOST_CHECK_GT(trace->receipt->cpu_usage_us, 0u);

      // Re-pushing the exact same failed transaction must fail with tx_duplicate (not push a second receipt!)
      auto trace_dup = chain.control->push_transaction(trx_meta, fc::time_point::maximum(), fc::microseconds::maximum(), 0, false, 0);
      BOOST_CHECK(!trace_dup->receipt.has_value());
      BOOST_REQUIRE(trace_dup->except.has_value());
      BOOST_CHECK_EQUAL(trace_dup->except->code(), tx_duplicate::code_value);
   }
} FC_LOG_AND_RETHROW() }

BOOST_AUTO_TEST_SUITE_END()
