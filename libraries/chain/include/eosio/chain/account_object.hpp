#pragma once
#include <eosio/chain/database_utils.hpp>
#include <eosio/chain/authority.hpp>
#include <eosio/chain/code_object.hpp>
#include <eosio/chain/block_timestamp.hpp>
#include <eosio/chain/abi_def.hpp>

#include "multi_index_includes.hpp"

namespace eosio { namespace chain {

   class account_object : public chainbase::object<account_object_type, account_object> {
      OBJECT_CTOR(account_object,(abi))

      id_type              id;
      account_name         name; //< name should not be changed within a chainbase modifier lambda
      block_timestamp_type creation_date;
      shared_blob          abi;

      void set_abi( const eosio::chain::abi_def& a ) {
         abi.resize_and_fill( fc::raw::pack_size( a ), [&a](char* data, std::size_t size) {
            fc::datastream<char*> ds( data, size );
            fc::raw::pack( ds, a );
         });
      }

      eosio::chain::abi_def get_abi()const {
         eosio::chain::abi_def a;
         EOS_ASSERT( abi.size() != 0, abi_not_found_exception, "No ABI set on account ${n}", ("n",name) );

         fc::datastream<const char*> ds( abi.data(), abi.size() );
         fc::raw::unpack( ds, a );
         return a;
      }
   };
   using account_id_type = account_object::id_type;

   struct by_name;
   using account_index = chainbase::shared_multi_index_container<
      account_object,
      indexed_by<
         ordered_unique<tag<by_id>, member<account_object, account_object::id_type, &account_object::id>>,
         ordered_unique<tag<by_name>, member<account_object, account_name, &account_object::name>>
      >
   >;

   class account_metadata_object : public chainbase::object<account_metadata_object_type, account_metadata_object>
   {
      OBJECT_CTOR(account_metadata_object);

      enum class flags_fields : uint32_t {
         privileged = 1
      };

      id_type               id;
      account_name          name; //< name should not be changed within a chainbase modifier lambda
      uint64_t              recv_sequence = 0;
      uint64_t              auth_sequence = 0;
      uint64_t              code_sequence = 0;
      uint64_t              abi_sequence  = 0;
      digest_type           code_hash;
      time_point            last_code_update;
      uint32_t              flags = 0;
      uint8_t               vm_type = 0;
      uint8_t               vm_version = 0;

      bool is_privileged()const { return has_field( flags, flags_fields::privileged ); }

      void set_privileged( bool privileged )  {
         flags = set_field( flags, flags_fields::privileged, privileged );
      }
   };

   struct by_name;
   using account_metadata_index = chainbase::shared_multi_index_container<
      account_metadata_object,
      indexed_by<
         ordered_unique<tag<by_id>, member<account_metadata_object, account_metadata_object::id_type, &account_metadata_object::id>>,
         ordered_unique<tag<by_name>, member<account_metadata_object, account_name, &account_metadata_object::name>>
      >
   >;

   class account_ram_correction_object : public chainbase::object<account_ram_correction_object_type, account_ram_correction_object>
   {
      OBJECT_CTOR(account_ram_correction_object);

      id_type      id;
      account_name name; //< name should not be changed within a chainbase modifier lambda
      uint64_t     ram_correction = 0;
   };

   struct by_name;
   using account_ram_correction_index = chainbase::shared_multi_index_container<
      account_ram_correction_object,
      indexed_by<
         ordered_unique<tag<by_id>, member<account_ram_correction_object, account_ram_correction_object::id_type, &account_ram_correction_object::id>>,
         ordered_unique<tag<by_name>, member<account_ram_correction_object, account_name, &account_ram_correction_object::name>>
      >
   >;

   struct free_object_usage {
      uint64_t user_size = 0;
      uint64_t user_count = 0;
      uint64_t ultra_size = 0;
      uint64_t ultra_count = 0;
   };

   class account_free_actions_object : public chainbase::object<account_free_actions_object_type, account_free_actions_object>
   {
      OBJECT_CTOR(account_free_actions_object);

      id_type           id;
      account_name      name; //< name should not be changed within a chainbase modifier lambda
      free_object_usage permission_object;
      free_object_usage shared_key;
      free_object_usage permission_level;
      free_object_usage wait;
      free_object_usage permission_link_object;

      static void refund( uint64_t count_to_refund, uint64_t size_to_refund, uint64_t& current_count, uint64_t& current_size, int64_t& delta_ram ) {
         EOS_ASSERT( current_count >= count_to_refund, action_validate_exception, "Cannot refund more objects than currently used" );
         EOS_ASSERT( current_size >= size_to_refund, action_validate_exception, "Cannot refund more RAM size than currently used" );
         current_count -= count_to_refund;
         current_size  -= size_to_refund;
         delta_ram     -= static_cast<int64_t>(size_to_refund);
      }

      static void assign_single( bool is_remove, uint64_t obj_size, uint64_t max_free_limit, bool is_eligible,
                                 free_object_usage& usage, int64_t& user_ram_delta, int64_t& ultra_ram_delta ) {
         int64_t remaining_free = static_cast<int64_t>(max_free_limit) - static_cast<int64_t>(usage.ultra_count);
         if( remaining_free < 0 && is_remove && usage.ultra_size >= obj_size ) {
            refund( 1, obj_size, usage.ultra_count, usage.ultra_size, ultra_ram_delta );
            return;
         }
         if( is_remove ) {
            if( usage.user_count == 0 ) {
               refund( 1, obj_size, usage.ultra_count, usage.ultra_size, ultra_ram_delta );
            } else {
               int64_t diff = static_cast<int64_t>(obj_size) - static_cast<int64_t>(usage.user_size);
               if( diff > 0 ) {
                  refund( 0, static_cast<uint64_t>(diff), usage.ultra_count, usage.ultra_size, ultra_ram_delta );
                  refund( 1, usage.user_size, usage.user_count, usage.user_size, user_ram_delta );
               } else {
                  refund( 1, obj_size, usage.user_count, usage.user_size, user_ram_delta );
               }
            }
         } else {
            if( remaining_free > 0 && is_eligible ) {
               usage.ultra_count += 1;
               usage.ultra_size  += obj_size;
               ultra_ram_delta   += static_cast<int64_t>(obj_size);
            } else {
               usage.user_size   += obj_size;
               usage.user_count  += 1;
               user_ram_delta    += static_cast<int64_t>(obj_size);
            }
         }
      }
   };

   struct by_name;
   using account_free_actions_index = chainbase::shared_multi_index_container<
      account_free_actions_object,
      indexed_by<
         ordered_unique<tag<by_id>, member<account_free_actions_object, account_free_actions_object::id_type, &account_free_actions_object::id>>,
         ordered_unique<tag<by_name>, member<account_free_actions_object, account_name, &account_free_actions_object::name>>
      >
   >;

} } // eosio::chain

CHAINBASE_SET_INDEX_TYPE(eosio::chain::account_object, eosio::chain::account_index)
CHAINBASE_SET_INDEX_TYPE(eosio::chain::account_metadata_object, eosio::chain::account_metadata_index)
CHAINBASE_SET_INDEX_TYPE(eosio::chain::account_ram_correction_object, eosio::chain::account_ram_correction_index)
CHAINBASE_SET_INDEX_TYPE(eosio::chain::account_free_actions_object, eosio::chain::account_free_actions_index)

FC_REFLECT(eosio::chain::account_object, (name)(creation_date)(abi))
FC_REFLECT(eosio::chain::account_metadata_object, (name)(recv_sequence)(auth_sequence)(code_sequence)(abi_sequence)
                                                  (code_hash)(last_code_update)(flags)(vm_type)(vm_version))
FC_REFLECT(eosio::chain::account_ram_correction_object, (name)(ram_correction))
FC_REFLECT(eosio::chain::free_object_usage, (user_size)(user_count)(ultra_size)(ultra_count))
FC_REFLECT(eosio::chain::account_free_actions_object, (name)(permission_object)(shared_key)(permission_level)(wait)(permission_link_object))
