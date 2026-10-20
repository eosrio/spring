#include <eosio/chain/webassembly/interface.hpp>
#include <eosio/chain/apply_context.hpp>

namespace eosio { namespace chain { namespace webassembly {
   inline static constexpr size_t max_assert_message = 1024;
   void interface::abort() const {
      EOS_ASSERT( false, abort_called, "abort() called" );
   }

   void interface::eosio_assert( bool condition, null_terminated_ptr msg ) const {
      if( BOOST_UNLIKELY( !condition ) ) {
         const size_t sz = strnlen( msg.data(), max_assert_message );
         std::string message( msg.data(), sz );
         EOS_THROW( eosio_assert_message_exception, "assertion failure with message: ${s}", ("s",message) );
      }
   }

   void interface::eosio_assert_message( bool condition, legacy_span<const char> msg ) const {
      if( BOOST_UNLIKELY( !condition ) ) {
         const size_t sz = msg.size() > max_assert_message ? max_assert_message : msg.size();
         std::string message( msg.data(), sz );
         EOS_THROW( eosio_assert_message_exception, "assertion failure with message: ${s}", ("s",message) );
      }
   }

   void interface::eosio_assert_code( bool condition, uint64_t error_code ) const {
      if( BOOST_UNLIKELY( !condition ) ) {
         if( error_code >= static_cast<uint64_t>(system_error_code::generic_system_error) ) {
            restricted_error_code_exception e( FC_LOG_MESSAGE(
                                                   error,
                                                   "eosio_assert_code called with reserved error code: ${error_code}",
                                                   ("error_code", error_code)
            ) );
            e.error_code = static_cast<uint64_t>(system_error_code::contract_restricted_error_code);
            throw e;
         } else {
            eosio_assert_code_exception e( FC_LOG_MESSAGE(
                                             error,
                                             "assertion failure with error code: ${error_code}",
                                             ("error_code", error_code)
            ) );
            e.error_code = error_code;
            throw e;
         }
      }
   }

   void interface::eosio_assert_code_name_what_message( bool condition, uint64_t error_code, null_terminated_ptr error_name, null_terminated_ptr error_what, null_terminated_ptr error_message ) {
      if( BOOST_UNLIKELY( !condition ) ) {
         if( error_code >= static_cast<uint64_t>(system_error_code::generic_system_error) ) {
            restricted_error_code_exception e( FC_LOG_MESSAGE(
                                                   error,
                                                   "eosio_assert_code called with reserved error code: ${error_code}",
                                                   ("error_code", error_code)
            ) );
            e.error_code = static_cast<uint64_t>(system_error_code::contract_restricted_error_code);
            throw e;
         } else {
            const size_t name_sz = strnlen( error_name.data(), max_assert_message );
            std::string name( error_name.data(), name_sz );

            const size_t what_sz = strnlen( error_what.data(), max_assert_message );
            std::string what( error_what.data(), what_sz );
            if( what.find(' ') == std::string::npos ) {
               std::replace( what.begin(), what.end(), '_', ' ' );
               auto pos = what.rfind("::");
               if( pos != std::string::npos ) {
                  what = what.substr( pos + 2 );
               }
            }

            const size_t msg_sz = strnlen( error_message.data(), max_assert_message );
            std::string message( error_message.data(), msg_sz );
            if( message == "" ) {
               message = what;
            }

            eosio_assert_code_name_what_message_exception e(
               FC_LOG_MESSAGE(
                  error,
                  "assertion failure with message: ${s}",
                  ("s", message)
               ),
               error_code,
               name,
               what
            );
            e.error_code = error_code;
            throw e;
         }
      }
   }

   //be aware that EOS VM OC handles eosio_exit internally and this function will not be called by OC
   void interface::eosio_exit( int32_t code ) const {
      throw wasm_exit{};
   }
}}} // ns eosio::chain::webassembly
