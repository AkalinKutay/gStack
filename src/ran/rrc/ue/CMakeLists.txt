# common/crypto/kdf needs OpenSSL, common/log needs fmt.
gstack_add_module(gstack_ran_rrc DEPS gstack_ran_api gstack_asn1 gstack_crypto
                  REQUIRES OpenSSL::Crypto fmt::fmt)
