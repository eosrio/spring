#pragma once
#include <eosio/chain/types.hpp>
#include <eosio/chain/action.hpp>
#include <eosio/chain/authority.hpp>
#include <eosio/chain/account_object.hpp>
#include <boost/container/flat_set.hpp>

namespace chainbase { class database; }

namespace eosio::chain {

class controller;
class apply_context;
class transaction_context;
struct transaction;

struct account_tier {
   name current_tier;
   bool is_eligible = false;
};

struct free_actions_tier_limits {
   uint64_t max_free_permission_objects = 0;
   uint64_t max_free_shared_keys = 0;
   uint64_t max_free_permission_levels = 0;
   uint64_t max_free_waits = 0;
   uint64_t max_free_permission_link_objects = 0;
};

struct payer_contract_action_id {
   name     paid_action;
   uint64_t paid_contract_action_id = 0;
};

struct payer_predicate {
   uint64_t            paid_contract_action_id = 0;
   uint64_t            maximum_power_usage = 0;
   std::optional<name> predicate_contract;
   std::optional<name> predicate_action;
};

struct authority_diff {
   int64_t              permission_objects = 0;
   std::vector<int64_t> shared_keys;
   int64_t              permission_levels = 0;
   int64_t              waits = 0;

   void fill_new( const shared_authority& auth );
   void fill_changed( const shared_authority& new_auth, const shared_authority& old_auth );
   void fill_removed( const shared_authority& auth );
};

namespace kyc {
   struct kyc_state {
      bool is_enabled = false;
   };
}

namespace ultra {

// Runtime mode toggle (--ultra-mode)
bool is_ultra_mode() noexcept;
void set_ultra_mode(bool enable) noexcept;

// Ultra system & contract names
inline constexpr name ultra_eosio_account{"ultra.eosio"_n};
inline constexpr name eosio_kyc_account{"eosio.kyc"_n};
inline constexpr name ram_sponsor_table{0xb9a58ad278a5c000ULL};   // "ramsponsor"_n
inline constexpr name default_tier_table{0x4a966d473972ae00ULL};  // "deftier.free"_n
inline constexpr name account_tier_table{0x32114d4f3972ae00ULL};  // "acctier.free"_n
inline constexpr name tier_limits_table{0x5dd4a3233972ae00ULL};   // "frtrlim.free"_n
inline constexpr name payer_permission{"payer"_n};
inline constexpr name paycntactid_table{"paycntactid"_n};
inline constexpr name payerpred_table{"payerpred"_n};
inline constexpr name billingcfg_table{"billing.cfg"_n};
inline constexpr name blcklstultra_table{"blcklstultra"_n};

// Sponsored RAM and free actions tier helpers
account_name get_default_tier(const chainbase::database& db);
account_name get_ram_sponsor(const chainbase::database& db);
void get_sponsored_system_states(const chainbase::database& db,
                                 name account,
                                 const account_free_actions_object*& free_actions_obj,
                                 free_actions_tier_limits& tier_limits,
                                 bool& is_eligible,
                                 name& ram_sponsor);
void get_newaccount_sponsored_system_default_states(chainbase::database& db,
                                                    name newaccount_name,
                                                    const account_free_actions_object*& free_actions_obj,
                                                    free_actions_tier_limits& tier_limits,
                                                    bool& is_eligible,
                                                    name& ram_sponsor);
void do_permission_payment_assignment(account_free_actions_object& free_actions_obj,
                                      const free_actions_tier_limits& tier_limits,
                                      const authority_diff& diff,
                                      bool is_eligible,
                                      int64_t& user_ram_delta,
                                      int64_t& ultra_ram_delta);

// Validate KYC condition on eosio.kyc contract when deploying code or ABI
void validate_kyc_condition(account_name account, const chainbase::database& db);

// Check Ultra account blacklist/greylist ("blcklstultra"_n table on "eosio"_n)
void check_account_blacklist_greylist_ultra(const controller& control, const boost::container::flat_set<account_name>& actors);

// Lookup @payer predicate contract/action and max power usage in "eosio"_n ("paycntactid"_n / "payerpred"_n) tables
bool find_payer_predicate(const chainbase::database& db,
                          account_name payer,
                          account_name contract,
                          action_name act_name,
                          account_name& pred_contract,
                          action_name& pred_action,
                          uint64_t& max_cpu_us);

// Check if a failed transaction exception is billable under Ultra BILL_FAILED_TRANSACTIONS
bool is_failed_transaction_billable(const controller& control,
                                    const fc::exception& e,
                                    bool deadline_exception_billable,
                                    bool& is_hard_fail);

} // namespace ultra
} // namespace eosio::chain

FC_REFLECT(eosio::chain::account_tier, (current_tier)(is_eligible))
FC_REFLECT(eosio::chain::free_actions_tier_limits, (max_free_permission_objects)(max_free_shared_keys)(max_free_permission_levels)(max_free_waits)(max_free_permission_link_objects))
FC_REFLECT(eosio::chain::payer_contract_action_id, (paid_action)(paid_contract_action_id))
FC_REFLECT(eosio::chain::payer_predicate, (paid_contract_action_id)(maximum_power_usage)(predicate_contract)(predicate_action))
FC_REFLECT(eosio::chain::kyc::kyc_state, (is_enabled))
