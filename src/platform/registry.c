#include <sqlite3.h>
#include <stdio.h>

#include "core/files.h"
#include "core/storage.h"
#include "gold.h"
#include "platform/registry.h"

enum {
    REGISTRY_BUSY_TIMEOUT_MS = 5000
};

static const char kmc_handlers[] =
    "SELECT handlerId FROM (SELECT handlerId, value FROM properties "
    "WHERE handlerId <> 'com.lab126.KPPMainApp' OR name='command' "
    "UNION ALL SELECT handlerId, '' FROM handlerIds) "
    "WHERE value LIKE '%/var/local/kmc/%' OR handlerId IN "
    "('org.kindlemodding.hotfix_launcher',"
    "'org.kindlemodding.emergency_launcher')";

static sqlite3 *open_registry(const char *path, int flags) {
    sqlite3 *database = NULL;

    if ((flags == SQLITE_OPEN_READWRITE && check_parent(path)) ||
        sqlite3_open_v2(path, &database, flags, NULL) != SQLITE_OK) {
        sqlite3_close(database);
        return NULL;
    }
    sqlite3_busy_timeout(database, REGISTRY_BUSY_TIMEOUT_MS);
    return database;
}

static int update_registry(const char *sql) {
    sqlite3 *database =
        open_registry("/var/local/appreg.db", SQLITE_OPEN_READWRITE);
    int changes = -1;

    if (!database) {
        return -1;
    }
    if (sqlite3_exec(database, sql, NULL, NULL, NULL) == SQLITE_OK) {
        changes = sqlite3_changes(database);
    } else {
        fprintf(stderr, "Application registry: %s\n", sqlite3_errmsg(database));
        sqlite3_exec(database, "ROLLBACK", NULL, NULL, NULL);
    }
    sqlite3_close(database);
    return changes;
}

int disable_ads(bool kindle4) {
    if ((!kindle4 &&
         update_registry(
             "BEGIN IMMEDIATE;"
             "UPDATE properties SET value='false' WHERE name='adunit.viewable';"
             "COMMIT;") < 0) ||
        remove_tree("/var/local/adunits")) {
        return -1;
    }
    return remove_tree("/mnt/us/.assets");
}

int install_appmgr_hook(void) {
    static const char sql[] =
        "INSERT OR REPLACE INTO properties (handlerId, name, value) "
        "SELECT handlerId, 'command', '/var/local/su -s " GOLD
        "/bin/gold root --rootless appmgr-start' FROM handlerIds "
        "WHERE handlerId='com.lab126.KPPMainApp'";

    /* The stock handler must exist. Do not invent a partial KPP
     * registration on firmware that does not support this boot route. */
    if (update_registry(sql) != 1) {
        fprintf(stderr, "Cannot register KPP startup command\n");
        return -1;
    }
    return 0;
}

int replace_scriptlets(void) {
    const char *sql =
        "BEGIN IMMEDIATE;"
        "CREATE TEMP TABLE old_handlers(id TEXT PRIMARY KEY);"
        "INSERT INTO old_handlers VALUES"
        "('tech.hackerdude.shell_integration.launcher'),"
        "('tech.hackerdude.shell_integration.extractor'),"
        "('com.notmarek.shell_integration.launcher'),"
        "('com.notmarek.shell_integration.extractor'),('org.gold.repair');"
        "DELETE FROM properties WHERE handlerId IN "
        "(SELECT id FROM old_handlers);"
        "DELETE FROM associations WHERE handlerId IN "
        "(SELECT id FROM old_handlers);"
        "DELETE FROM handlerIds WHERE handlerId IN "
        "(SELECT id FROM old_handlers);"
        "DELETE FROM mimetypes WHERE ext IN ('sh','SH') AND NOT EXISTS"
        "(SELECT 1 FROM associations WHERE contentId='MT:text/x-shellscript');"
        "DELETE FROM extenstions WHERE ext IN ('sh','SH') AND NOT EXISTS"
        "(SELECT 1 FROM associations WHERE contentId='MT:text/x-shellscript');"
        "DROP TABLE old_handlers;COMMIT;";

    if (update_registry(sql) < 0 ||
        remove_file(GOLD "/bin/sh_integration_launcher")) {
        return -1;
    }
    return remove_file(GOLD "/lib/sh_integration_extractor.so");
}

int registry_has_kmc(const struct device *device) {
    char path[PATH_MAX];
    sqlite3_stmt *query = NULL;
    sqlite3 *database;
    int status;

    if (resolve_file(device, "/var/local/appreg.db", path)) {
        return -1;
    }
    database = open_registry(path, SQLITE_OPEN_READONLY);
    if (!database) {
        return -1;
    }
    status = sqlite3_prepare_v2(database, kmc_handlers, -1, &query, NULL);
    if (status == SQLITE_OK) {
        status = sqlite3_step(query);
    }
    sqlite3_finalize(query);
    sqlite3_close(database);
    return status == SQLITE_ROW ? 1 : status == SQLITE_DONE ? 0 : -1;
}

int remove_kmc_registry(void) {
    static const char cleanup[] =
        "CREATE TEMP TABLE removed_types AS SELECT contentId FROM associations "
        "WHERE interface='application' AND handlerId IN (SELECT handlerId FROM "
        "removed_handlers);"
        "DELETE FROM associations WHERE handlerId IN (SELECT handlerId FROM "
        "removed_handlers);"
        "DELETE FROM removed_types WHERE contentId IN "
        "(SELECT contentId FROM associations WHERE interface='application');"
        "DELETE FROM associations WHERE "
        "handlerId='com.lab126.generic.extractor' AND "
        "contentId IN (SELECT 'GL:*.' || ext FROM mimetypes WHERE mimetype IN "
        "(SELECT contentId FROM removed_types));"
        "DELETE FROM mimetypes WHERE mimetype IN (SELECT contentId FROM "
        "removed_types);"
        "DELETE FROM extenstions WHERE mimetype IN (SELECT contentId FROM "
        "removed_types);"
        "DELETE FROM properties WHERE handlerId IN (SELECT handlerId FROM "
        "removed_handlers);"
        "DELETE FROM handlerIds WHERE handlerId IN (SELECT handlerId FROM "
        "removed_handlers);"
        "DROP TABLE removed_types;DROP TABLE removed_handlers;"
        "DELETE FROM associations WHERE handlerId IN "
        "('org.kindlemodding.hotfix_launcher','org.kindlemodding.emergency_"
        "launcher') "
        "OR (handlerId='com.lab126.generic.extractor' AND contentId IN "
        "('GL:*.run_hotfix','GL:*.run_emergency'));"
        "DELETE FROM mimetypes WHERE mimetype IN "
        "('MT:kindlemodding/run_hotfix','MT:kindlemodding/run_emergency');"
        "DELETE FROM extenstions WHERE mimetype IN "
        "('MT:kindlemodding/run_hotfix','MT:kindlemodding/run_emergency');"
        "DELETE FROM properties WHERE handlerId='com.lab126.KPPMainApp' "
        "AND name='command' AND value LIKE '%/var/local/kmc/%';"
        "COMMIT;";
    char *sql = sqlite3_mprintf("BEGIN IMMEDIATE;"
                                "CREATE TEMP TABLE removed_handlers AS SELECT "
                                "DISTINCT handlerId FROM (%s) "
                                "WHERE handlerId <> 'com.lab126.KPPMainApp';%s",
                                kmc_handlers,
                                cleanup);
    int status;

    if (!sql) {
        return -1;
    }
    status = update_registry(sql);
    sqlite3_free(sql);
    return status < 0 ? -1 : 0;
}
