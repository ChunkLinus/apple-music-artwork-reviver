#ifndef AM_DIAGNOSTICS_H
#define AM_DIAGNOSTICS_H

#include "db.h"
#include "musicdb.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AM_MAX_DNS_ADDRS 8
#define AM_MAX_RECS      10

typedef struct AmDnsResult {
    char domain[128];
    char addresses[AM_MAX_DNS_ADDRS][64];
    size_t addr_count;
    int is_fake_ip;
    char error[256];
} AmDnsResult;

typedef struct AmUrlProbe {
    int status_code;
    char content_type[128];
    int ok;
    char error[256];
} AmUrlProbe;

typedef struct AmDiagReport {
    AmLibraryStats stats;
    AmDnsResult dns_checks[3];
    size_t dns_count;
    int uwp_checked;
    int uwp_exempt; /* 1=yes, 0=no, -1=unknown */
    char uwp_detail[256];
    AmUrlProbe *url_probes;
    size_t url_probe_count;
    int musicdb_checked;
    AmMissingReport missing;
    char recommendations[AM_MAX_RECS][640];
    size_t rec_count;
} AmDiagReport;

/* Check whether an IPv4 dotted-quad string falls inside 198.18.0.0/15 (Fake-IP). */
int am_is_fake_ip_address(const char *ip_str);

/* Populate actionable recommendations into report. */
void am_build_recommendations(AmDiagReport *report);

/* Run full read-only diagnostics. Caller frees allocated fields via am_diag_free(). */
int am_run_diagnostics(
    const char *db_path,
    int check_integrity,
    int check_network,
    size_t check_urls_limit,
    int check_musicdb,
    AmDiagReport *out,
    char *errbuf,
    size_t errbuf_len
);

void am_diag_free(AmDiagReport *report);

#ifdef __cplusplus
}
#endif

#endif /* AM_DIAGNOSTICS_H */
