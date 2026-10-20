#include <eosio/chain/ultra_consensus.hpp>
#include <eosio/chain/controller.hpp>
#include <eosio/chain/contract_table_objects.hpp>
#include <eosio/chain/account_object.hpp>
#include <eosio/chain/permission_object.hpp>
#include <eosio/chain/global_property_object.hpp>
#include <eosio/chain/protocol_feature_manager.hpp>
#include <eosio/chain/resource_limits.hpp>
#include <eosio/chain/exceptions.hpp>
#include <fc/io/raw.hpp>
#include <atomic>

namespace eosio::chain {

void authority_diff::fill_new( const shared_authority& auth ) {
   ++permission_objects;
   shared_keys.reserve( shared_keys.size() + auth.keys.size() );
   for( const auto& k : auth.keys ) {
      shared_keys.push_back( static_cast<int64_t>( fc::raw::pack_size( k.key ) + config::billable_size_v<key_weight> ) );
   }
   permission_levels += static_cast<int64_t>( auth.accounts.size() );
   waits += static_cast<int64_t>( auth.waits.size() );
}

void authority_diff::fill_removed( const shared_authority& auth ) {
   --permission_objects;
   shared_keys.reserve( shared_keys.size() + auth.keys.size() );
   for( const auto& k : auth.keys ) {
      shared_keys.push_back( -static_cast<int64_t>( fc::raw::pack_size( k.key ) + config::billable_size_v<key_weight> ) );
   }
   permission_levels -= static_cast<int64_t>( auth.accounts.size() );
   waits -= static_cast<int64_t>( auth.waits.size() );
}

void authority_diff::fill_changed( const shared_authority& new_auth, const shared_authority& old_auth ) {
   size_t old_idx = 0;
   size_t new_idx = 0;
   while( old_idx < old_auth.keys.size() && new_idx < new_auth.keys.size() ) {
      const auto& old_kw = old_auth.keys[old_idx];
      const auto& new_kw = new_auth.keys[new_idx];
      if( old_kw == new_kw ) {
         ++old_idx;
         ++new_idx;
      } else if( old_kw.key == new_kw.key ) {
         shared_keys.push_back( static_cast<int64_t>( fc::raw::pack_size( new_kw.key ) + config::billable_size_v<key_weight> ) );
         shared_keys.push_back( -static_cast<int64_t>( fc::raw::pack_size( old_kw.key ) + config::billable_size_v<key_weight> ) );
         ++old_idx;
         ++new_idx;
      } else if( old_kw.key.to_public_key() < new_kw.key.to_public_key() ) {
         shared_keys.push_back( -static_cast<int64_t>( fc::raw::pack_size( old_kw.key ) + config::billable_size_v<key_weight> ) );
         ++old_idx;
      } else {
         shared_keys.push_back( static_cast<int64_t>( fc::raw::pack_size( new_kw.key ) + config::billable_size_v<key_weight> ) );
         ++new_idx;
      }
   }
   while( old_idx < old_auth.keys.size() ) {
      const auto& old_kw = old_auth.keys[old_idx];
      shared_keys.push_back( -static_cast<int64_t>( fc::raw::pack_size( old_kw.key ) + config::billable_size_v<key_weight> ) );
      ++old_idx;
   }
   while( new_idx < new_auth.keys.size() ) {
      const auto& new_kw = new_auth.keys[new_idx];
      shared_keys.push_back( static_cast<int64_t>( fc::raw::pack_size( new_kw.key ) + config::billable_size_v<key_weight> ) );
      ++new_idx;
   }
   permission_levels += static_cast<int64_t>( new_auth.accounts.size() ) - static_cast<int64_t>( old_auth.accounts.size() );
   waits += static_cast<int64_t>( new_auth.waits.size() ) - static_cast<int64_t>( old_auth.waits.size() );
}

namespace ultra {

namespace {
   std::atomic<bool> g_ultra_mode{false};

   template<typename T>
   std::optional<T> get_singleton(const chainbase::database& db, name scope, name table, name code) {
      const auto* tid = db.find<table_id_object, by_code_scope_table>(
         boost::make_tuple(code, scope, table)
      );
      if( !tid ) return std::nullopt;
      const auto& kv_idx = db.get_index<key_value_index, by_scope_primary>();
      auto itr = kv_idx.lower_bound( boost::make_tuple( tid->id ) );
      if( itr == kv_idx.end() || itr->t_id != tid->id ) return std::nullopt;
      T val;
      fc::datastream<const char*> ds( itr->value.data(), itr->value.size() );
      fc::raw::unpack( ds, val );
      return val;
   }

   bool is_kyc_contract_loaded(const chainbase::database& db) {
      const auto* acc = db.find<account_object, by_name>( eosio_kyc_account );
      if( !acc ) return false;
      const auto& meta = db.get<account_metadata_object, by_name>( eosio_kyc_account );
      return meta.code_hash != digest_type();
   }

   bool is_kyc_exception_account(const name& account, const chainbase::database& db) {
      constexpr uint64_t ultra_val = 0xd473730000000000ULL; // "ultra"_n
      constexpr uint64_t eosio_val = 0x5530ea0000000000ULL; // "eosio"_n
      uint64_t acct_val = account.to_uint64_t();
      if( acct_val == ultra_val || acct_val == eosio_val )
         return true;
      if( ((acct_val ^ eosio_val) >> 34) == 0 )
         return true;
      if( (acct_val ^ ultra_val) < 0x400000000ULL )
         return true;
      constexpr name producers_table{0xade89d2157c00000ULL}; // "producers"_n
      const auto* tid = db.find<table_id_object, by_code_scope_table>(
         boost::make_tuple( config::system_account_name, config::system_account_name, producers_table )
      );
      if( !tid ) return false;
      const auto* kv = db.find<key_value_object, by_scope_primary>(
         boost::make_tuple( tid->id, acct_val )
      );
      return kv != nullptr;
   }
}

bool is_ultra_mode() noexcept {
   return g_ultra_mode.load(std::memory_order_relaxed);
}

void set_ultra_mode(bool enable) noexcept {
   g_ultra_mode.store(enable, std::memory_order_relaxed);
}

account_name get_default_tier(const chainbase::database& db) {
   auto opt = get_singleton<name>( db, config::system_account_name, default_tier_table, config::system_account_name );
   return opt.value_or( name() );
}

account_name get_ram_sponsor(const chainbase::database& db) {
   auto opt = get_singleton<name>( db, config::system_account_name, ram_sponsor_table, config::system_account_name );
   return opt.value_or( name() );
}

void get_sponsored_system_states(const chainbase::database& db,
                                 name account,
                                 const account_free_actions_object*& free_actions_obj,
                                 free_actions_tier_limits& tier_limits,
                                 bool& is_eligible,
                                 name& ram_sponsor) {
   name default_tier = get_default_tier( db );
   ram_sponsor = get_ram_sponsor( db );
   if( ram_sponsor == name() || default_tier == name() )
      return;

   free_actions_obj = db.find<account_free_actions_object, by_name>( account );
   if( !free_actions_obj )
      return;

   auto opt_tier = get_singleton<account_tier>( db, account, account_tier_table, config::system_account_name );
   EOS_ASSERT( opt_tier.has_value(), action_validate_exception, "Account tier entry not found for account" );

   auto opt_limits = get_singleton<free_actions_tier_limits>( db, opt_tier->current_tier, tier_limits_table, config::system_account_name );
   EOS_ASSERT( opt_limits.has_value(), action_validate_exception, "Free actions tier limits not found for tier" );

   tier_limits = *opt_limits;
   is_eligible = opt_tier->is_eligible;
}

void get_newaccount_sponsored_system_default_states(chainbase::database& db,
                                                    name newaccount_name,
                                                    const account_free_actions_object*& free_actions_obj,
                                                    free_actions_tier_limits& tier_limits,
                                                    bool& is_eligible,
                                                    name& ram_sponsor) {
   name default_tier = get_default_tier( db );
   ram_sponsor = get_ram_sponsor( db );
   if( ram_sponsor == name() || default_tier == name() )
      return;

   free_actions_obj = &db.create<account_free_actions_object>( [&]( auto& a ) {
      a.name = newaccount_name;
   });

   auto opt_limits = get_singleton<free_actions_tier_limits>( db, default_tier, tier_limits_table, config::system_account_name );
   EOS_ASSERT( opt_limits.has_value(), action_validate_exception, "Free actions tier limits not found for default tier" );

   tier_limits = *opt_limits;
   is_eligible = true;
}

void do_permission_payment_assignment(account_free_actions_object& free_actions_obj,
                                      const free_actions_tier_limits& tier_limits,
                                      const authority_diff& diff,
                                      bool is_eligible,
                                      int64_t& user_ram_delta,
                                      int64_t& ultra_ram_delta) {
   if( diff.permission_objects != 0 ) {
      bool is_remove = diff.permission_objects < 0;
      uint64_t count = static_cast<uint64_t>( is_remove ? -diff.permission_objects : diff.permission_objects );
      for( uint64_t i = 0; i < count; ++i ) {
         account_free_actions_object::assign_single(
            is_remove,
            config::billable_size_v<permission_object>,
            tier_limits.max_free_permission_objects,
            is_eligible,
            free_actions_obj.permission_object,
            user_ram_delta,
            ultra_ram_delta
         );
      }
   }

   for( int64_t key_diff : diff.shared_keys ) {
      bool is_remove = key_diff < 0;
      uint64_t key_size = static_cast<uint64_t>( is_remove ? -key_diff : key_diff );
      account_free_actions_object::assign_single(
         is_remove,
         key_size,
         tier_limits.max_free_shared_keys,
         is_eligible,
         free_actions_obj.shared_key,
         user_ram_delta,
         ultra_ram_delta
      );
   }

   if( diff.permission_levels != 0 ) {
      bool is_remove = diff.permission_levels < 0;
      uint64_t count = static_cast<uint64_t>( is_remove ? -diff.permission_levels : diff.permission_levels );
      for( uint64_t i = 0; i < count; ++i ) {
         account_free_actions_object::assign_single(
            is_remove,
            config::billable_size_v<permission_level_weight>,
            tier_limits.max_free_permission_levels,
            is_eligible,
            free_actions_obj.permission_level,
            user_ram_delta,
            ultra_ram_delta
         );
      }
   }

   if( diff.waits != 0 ) {
      bool is_remove = diff.waits < 0;
      uint64_t count = static_cast<uint64_t>( is_remove ? -diff.waits : diff.waits );
      for( uint64_t i = 0; i < count; ++i ) {
         account_free_actions_object::assign_single(
            is_remove,
            config::billable_size_v<wait_weight>,
            tier_limits.max_free_waits,
            is_eligible,
            free_actions_obj.wait,
            user_ram_delta,
            ultra_ram_delta
         );
      }
   }
}

void validate_kyc_condition(account_name account, const chainbase::database& db) {
   if( !is_kyc_contract_loaded( db ) )
      return;

   constexpr name kyc_state_table{0x87900c64d9500000ULL}; // "kycstate"_n
   auto opt_state = get_singleton<kyc::kyc_state>( db, eosio_kyc_account, kyc_state_table, eosio_kyc_account );
   if( opt_state.has_value() && !opt_state->is_enabled )
      return;

   if( is_kyc_exception_account( account, db ) )
      return;

   constexpr name kyc_table{0x8790000000000000ULL}; // "kyc"_n
   const auto* tid = db.find<table_id_object, by_code_scope_table>(
      boost::make_tuple( eosio_kyc_account, account, kyc_table )
   );
   EOS_ASSERT( tid != nullptr, action_validate_exception,
               "Account ${account} has not passed KYC check", ("account", account) );

   const auto& kv_idx = db.get_index<key_value_index, by_scope_primary>();
   auto itr = kv_idx.lower_bound( boost::make_tuple( tid->id ) );
   EOS_ASSERT( itr != kv_idx.end() && itr->t_id == tid->id, action_validate_exception,
               "Account ${account} has not passed KYC check", ("account", account) );
}

void check_account_blacklist_greylist_ultra(const controller& control, const boost::container::flat_set<account_name>& actors) {
   if( actors.empty() ) return;
   const auto& db = control.db();
   const auto* tid = db.find<table_id_object, by_code_scope_table>(
      boost::make_tuple( config::system_account_name, config::system_account_name, blcklstultra_table )
   );
   if( !tid ) return;

   const auto& kv_idx = db.get_index<key_value_index, by_scope_primary>();

   for( const auto& actor : actors ) {
      auto itr = kv_idx.find( boost::make_tuple( tid->id, actor.to_uint64_t() ) );
      if( itr != kv_idx.end() && itr->value.size() >= 12 ) {
         uint32_t level = 0;
         std::memcpy( &level, itr->value.data() + 8, sizeof(uint32_t) );
         if( level == 1 ) {
            uint32_t ordinal = block_timestamp_type( control.is_building_block() ? control.pending_block_time() : control.head().block_time() ).slot;
            auto limit = control.get_resource_limits_manager().get_account_recovered_cpu_limit( actor, ordinal, 0 );
            if( limit.max != -1 && limit.max < limit.used ) {
               EOS_THROW( ultra_greylist_exception,
                          "Account ${account} is on the Ultra greylist", ("account", actor) );
            }
         } else if( level == 2 ) {
            EOS_THROW( ultra_blacklist_exception,
                       "Account ${account} is on the Ultra blacklist", ("account", actor) );
         } else {
            EOS_THROW( action_validate_exception,
                       "Invalid level ${level} in blcklstultra for account ${account}",
                       ("level", level)("account", actor) );
         }
      }
   }
}

bool find_payer_predicate(const chainbase::database& db,
                          account_name payer,
                          account_name contract,
                          action_name act_name,
                          account_name& pred_contract,
                          action_name& pred_action,
                          uint64_t& max_cpu_us) {
   pred_contract = account_name();
   pred_action = action_name();
   max_cpu_us = 0;

   const auto* tid_cnt = db.find<table_id_object, by_code_scope_table>(
      boost::make_tuple( config::system_account_name, contract, paycntactid_table )
   );
   if( !tid_cnt ) return false;

   const auto* kv_cnt = db.find<key_value_object, by_scope_primary>(
      boost::make_tuple( tid_cnt->id, act_name.to_uint64_t() )
   );
   if( !kv_cnt ) return false;

   payer_contract_action_id act_id;
   fc::datastream<const char*> ds_cnt( kv_cnt->value.data(), kv_cnt->value.size() );
   fc::raw::unpack( ds_cnt, act_id );

   const auto* tid_pred = db.find<table_id_object, by_code_scope_table>(
      boost::make_tuple( config::system_account_name, payer, payerpred_table )
   );
   if( !tid_pred ) return false;

   const auto* kv_pred = db.find<key_value_object, by_scope_primary>(
      boost::make_tuple( tid_pred->id, act_id.paid_contract_action_id )
   );
   if( !kv_pred ) return false;

   payer_predicate pred;
   fc::datastream<const char*> ds_pred( kv_pred->value.data(), kv_pred->value.size() );
   fc::raw::unpack( ds_pred, pred );

   max_cpu_us = pred.maximum_power_usage;
   if( pred.predicate_contract.has_value() && pred.predicate_action.has_value() ) {
      pred_contract = *pred.predicate_contract;
      pred_action = *pred.predicate_action;
   }
   return true;
}

bool is_failed_transaction_billable(const controller& control,
                                    const fc::exception& e,
                                    bool deadline_exception_billable,
                                    bool& is_hard_fail) {
   is_hard_fail = false;
   if( !control.is_builtin_activated( builtin_protocol_feature_t::bill_failed_transactions ) )
      return false;

   auto cfg = control.get_failed_txn_billing_cfg();
   if( !cfg || !cfg->on )
      return false;

   uint32_t code = static_cast<uint32_t>( e.code() );
   if( dynamic_cast<const eosio_assert_code_name_what_message_exception*>(&e) ) {
      code = static_cast<uint32_t>( eosio_assert_code_exception::code_value );
   }

   if( std::find( cfg->hard_failure_codes.begin(), cfg->hard_failure_codes.end(), code ) != cfg->hard_failure_codes.end() ) {
      is_hard_fail = true;
      return true;
   }

   if( code == static_cast<uint32_t>( apply_block_transaction_soft_failure::code_value ) ) {
      return true;
   }

   if( std::find( cfg->soft_failure_codes.begin(), cfg->soft_failure_codes.end(), code ) != cfg->soft_failure_codes.end() ) {
      if( code == static_cast<uint32_t>( deadline_exception::code_value ) ) {
         return deadline_exception_billable;
      }
      return true;
   }

   return false;
}

} // namespace ultra
} // namespace eosio::chain
