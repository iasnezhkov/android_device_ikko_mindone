// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include <plugins/plugin.h>
#include <plugins/plugin_loader.h>

plugin_t *android_log_plugin_create();
plugin_t *openssl_plugin_create();
plugin_t *kdf_plugin_create();
plugin_t *fips_prf_plugin_create();
plugin_t *random_plugin_create();
plugin_t *nonce_plugin_create();
plugin_t *xcbc_plugin_create();
plugin_t *hmac_plugin_create();
plugin_t *x509_plugin_create();
plugin_t *pem_plugin_create();
plugin_t *pubkey_plugin_create();
plugin_t *pkcs1_plugin_create();
plugin_t *pkcs8_plugin_create();
plugin_t *constraints_plugin_create();
plugin_t *vici_plugin_create();
plugin_t *kernel_netlink_plugin_create();
plugin_t *socket_default_plugin_create();
plugin_t *eap_identity_plugin_create();
plugin_t *eap_aka_plugin_create();
plugin_t *eap_sim_plugin_create();
plugin_t *eap_simaka_wod_plugin_create();
plugin_t *wod_attr_plugin_create();

static void register_plugins(void) __attribute__((constructor));
static void register_plugins(void)
{
	plugin_constructor_register("android-log", android_log_plugin_create);
	plugin_constructor_register("openssl", openssl_plugin_create);
	plugin_constructor_register("kdf", kdf_plugin_create);
	plugin_constructor_register("fips-prf", fips_prf_plugin_create);
	plugin_constructor_register("random", random_plugin_create);
	plugin_constructor_register("nonce", nonce_plugin_create);
	plugin_constructor_register("xcbc", xcbc_plugin_create);
	plugin_constructor_register("hmac", hmac_plugin_create);
	plugin_constructor_register("x509", x509_plugin_create);
	plugin_constructor_register("pem", pem_plugin_create);
	plugin_constructor_register("pubkey", pubkey_plugin_create);
	plugin_constructor_register("pkcs1", pkcs1_plugin_create);
	plugin_constructor_register("pkcs8", pkcs8_plugin_create);
	plugin_constructor_register("constraints", constraints_plugin_create);
	plugin_constructor_register("vici", vici_plugin_create);
	plugin_constructor_register("kernel-netlink", kernel_netlink_plugin_create);
	plugin_constructor_register("socket-default", socket_default_plugin_create);
	plugin_constructor_register("eap-identity", eap_identity_plugin_create);
	plugin_constructor_register("eap-aka", eap_aka_plugin_create);
	plugin_constructor_register("eap-sim", eap_sim_plugin_create);
	plugin_constructor_register("eap-simaka-wod", eap_simaka_wod_plugin_create);
	plugin_constructor_register("wod-attr", wod_attr_plugin_create);
}

static void unregister_plugins(void) __attribute__((destructor));
static void unregister_plugins(void)
{
	plugin_constructor_register("android-log", NULL);
	plugin_constructor_register("openssl", NULL);
	plugin_constructor_register("kdf", NULL);
	plugin_constructor_register("fips-prf", NULL);
	plugin_constructor_register("random", NULL);
	plugin_constructor_register("nonce", NULL);
	plugin_constructor_register("xcbc", NULL);
	plugin_constructor_register("hmac", NULL);
	plugin_constructor_register("x509", NULL);
	plugin_constructor_register("pem", NULL);
	plugin_constructor_register("pubkey", NULL);
	plugin_constructor_register("pkcs1", NULL);
	plugin_constructor_register("pkcs8", NULL);
	plugin_constructor_register("constraints", NULL);
	plugin_constructor_register("vici", NULL);
	plugin_constructor_register("kernel-netlink", NULL);
	plugin_constructor_register("socket-default", NULL);
	plugin_constructor_register("eap-identity", NULL);
	plugin_constructor_register("eap-aka", NULL);
	plugin_constructor_register("eap-sim", NULL);
	plugin_constructor_register("eap-simaka-wod", NULL);
	plugin_constructor_register("wod-attr", NULL);
}
