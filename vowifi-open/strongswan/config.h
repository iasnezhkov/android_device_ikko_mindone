// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#ifndef STRONGSWAN_MINDONE_CONFIG_H_
#define STRONGSWAN_MINDONE_CONFIG_H_

#define CONFIG_H_INCLUDED 1
#define VERSION "6.0.7"
#define PACKAGE_VERSION "6.0.7"
#define IPSEC_DIR "/vendor/bin"
#define IPSEC_PIDDIR "/data/vendor/ipsec"
#define IPSEC_CONFDIR "/vendor/etc/ipsec"
#define SWANCTLDIR "/vendor/etc/ipsec"
#define PLUGINDIR "/vendor/lib64/ipsec"
#define STRONGSWAN_CONF "/vendor/etc/ipsec/strongswan.open.conf"
#define DEV_RANDOM "/dev/random"
#define DEV_URANDOM "/dev/urandom"
#define ROUTING_TABLE 0
#define ROUTING_TABLE_PRIO 220
#define FIPS_MODE 0

#define MONOLITHIC 1
#define STATIC_PLUGIN_CONSTRUCTORS 1
#define CAPABILITIES 1
#define CAPABILITIES_NATIVE 1
#define USE_IKEV2 1
#define USE_BUILTIN_PRINTF 1

#define HAVE___BOOL 1
#define HAVE_STDBOOL_H 1
#define HAVE_ALLOCA_H 1
#define HAVE_ALLOCA 1
#define HAVE_CLOCK_GETTIME 1
#define HAVE_DLADDR 1
#define HAVE_PRCTL 1
#define HAVE_SYS_CAPABILITY_H 1
#define HAVE_LINUX_UDP_H 1
#define HAVE_IN6ADDR_ANY 1
#define HAVE_STRUCT_SADB_X_POLICY_SADB_X_POLICY_PRIORITY 1
#define HAVE_IPSEC_MODE_BEET 1
#define HAVE_IPSEC_DIR_FWD 1
#define HAVE_GETTID 1
#define HAVE_MMAP 1
#define HAVE_STRERROR_R 1
#define HAVE_PTHREAD_CONDATTR_INIT 1
#define HAVE_PTHREAD_CONDATTR_SETCLOCK 1
#define HAVE_PTHREAD_RWLOCK_INIT 1
#define HAVE_SEM_TIMEDWAIT 1
#define HAVE_GCC_ATOMIC_OPERATIONS 1
#define HAVE_RTA_TABLE 1
#define HAVE_RTA_PREF 1

#endif
