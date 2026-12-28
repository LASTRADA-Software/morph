// SPDX-License-Identifier: Apache-2.0
#include <Lightweight/Lightweight.hpp>
#include <Lightweight/SqlMigration.hpp>
#include <string>

#include "lims/org/core/types.hpp"
#include "lims/org/db/org_entity.hpp"
#include "lims/org/dto/role_dto.hpp"

using namespace Lightweight::SqlColumnTypeDefinitions;
using Lightweight::SqlForeignKeyReferenceDefinition;

// The macro names a struct and a static object whose constructor registers the migration, so neither can be const,
// local to an anonymous namespace, or free of a throwing initializer.
// NOLINTBEGIN(bugprone-throwing-static-initialization,cert-err58-cpp,misc-use-internal-linkage,misc-use-anonymous-namespace,cppcoreguidelines-avoid-non-const-global-variables)
LIGHTWEIGHT_SQL_MIGRATION(20261109000001, "Create org_companies and org_sites, seeded with one of each") {
    plan.CreateTableIfNotExists("org_companies")
        .PrimaryKeyWithAutoIncrement("id", Bigint())
        .RequiredColumn("name", Varchar(128))
        .RequiredColumn("base_currency", Integer())
        .RequiredColumn("fiscal_year_start", Integer());
    plan.CreateTableIfNotExists("org_sites")
        .PrimaryKeyWithAutoIncrement("id", Bigint())
        .RequiredForeignKey("company_id", Bigint(),
                            SqlForeignKeyReferenceDefinition{.tableName = "org_companies", .columnName = "id"})
        .RequiredColumn("name", Varchar(128));
    // Every record that existed before companies needs one to belong to, so a deployment starts with one company
    // and one site, which a later migration moves the existing records to.
    plan.Insert("org_companies")
        .Set("id", lims::db::kSeededCompanyId)
        .Set("name", std::string{"Main laboratory"})
        .Set("base_currency", static_cast<int>(lims::CurrencyCode::EUR))
        .Set("fiscal_year_start", static_cast<int>(lims::Month::January));
    plan.Insert("org_sites")
        .Set("id", lims::db::kSeededSiteId)
        .Set("company_id", lims::db::kSeededCompanyId)
        .Set("name", std::string{"Main site"});
}

LIGHTWEIGHT_SQL_MIGRATION(20261109000003, "Create org_role_assignments") {
    plan.CreateTableIfNotExists("org_role_assignments")
        .PrimaryKeyWithAutoIncrement("id", Bigint())
        .RequiredColumn("principal", Varchar(64))
        .RequiredColumn("role", Integer())
        .RequiredColumn("scope_kind", Integer())
        .RequiredColumn("scope_id", Bigint())
        .RequiredColumn("granted_by", Varchar(64))
        .RequiredColumn("granted_at", Bigint());
}

LIGHTWEIGHT_SQL_MIGRATION(20261110000001, "Create org_value_limits") {
    plan.CreateTableIfNotExists("org_value_limits")
        .PrimaryKeyWithAutoIncrement("id", Bigint())
        .RequiredColumn("principal", Varchar(64))
        .RequiredForeignKey("company_id", Bigint(),
                            SqlForeignKeyReferenceDefinition{.tableName = "org_companies", .columnName = "id"})
        .RequiredColumn("limit_num", Bigint())
        .RequiredColumn("limit_den", Bigint())
        .RequiredColumn("set_by", Varchar(64))
        .RequiredColumn("set_at", Bigint());
}
LIGHTWEIGHT_SQL_MIGRATION(20261110000002, "One org_value_limits row per principal and company") {
    plan.CreateUniqueIndex("idx_org_value_limits_principal_company", "org_value_limits", {"principal", "company_id"});
}
LIGHTWEIGHT_SQL_MIGRATION(20261130000001, "Give people a display name") {
    plan.CreateTableIfNotExists("org_people")
        .PrimaryKeyWithAutoIncrement("id", Bigint())
        .RequiredColumn("principal", Varchar(64))
        .RequiredColumn("display_name", Varchar(128));
    // One name per person: the index settles two first namings of one principal.
    plan.CreateUniqueIndex("idx_org_people_principal", "org_people", {"principal"});
}
LIGHTWEIGHT_SQL_MIGRATION(20261120000003, "A value limit belongs to a role") {
    plan.AlterTable("org_value_limits").AddNotRequiredColumn("role", Integer());
    // Every limit set before limits had a role was an invoice approver's: no other role had one.
    static_assert(static_cast<int>(lims::LimsRole::InvoiceApprover) == 5,
                  "the statement spells the invoice approver role as a literal");
    plan.Update("org_value_limits").Set("role", 5).WhereExpression("role IS NULL");
    // The index of one limit per principal and company becomes one per principal, company and role. Lightweight's
    // migration builder drops an index by column, not by name, so the drop is raw SQL.
    plan.RawSql("DROP INDEX idx_org_value_limits_principal_company");
    plan.CreateUniqueIndex("idx_org_value_limits_principal_company_role", "org_value_limits",
                           {"principal", "company_id", "role"});
}
LIGHTWEIGHT_SQL_MIGRATION(20261223000001, "Create org_signing_credentials and org_signatures") {
    plan.CreateTableIfNotExists("org_signing_credentials")
        .PrimaryKeyWithAutoIncrement("id", Bigint())
        .RequiredColumn("principal", Varchar(64))
        .RequiredColumn("salt", Varchar(64))
        .RequiredColumn("digest", Varchar(64))
        .RequiredColumn("failures", Bigint())
        .RequiredColumn("iterations", Bigint());
    // One password per person: the index settles two first settings of one principal.
    plan.CreateUniqueIndex("idx_org_signing_credentials_principal", "org_signing_credentials", {"principal"});
    plan.CreateTableIfNotExists("org_signatures")
        .PrimaryKeyWithAutoIncrement("id", Bigint())
        .RequiredColumn("record", Varchar(64))
        .RequiredColumn("meaning", Integer())
        .RequiredColumn("reason", Varchar(512))
        .RequiredColumn("signer", Varchar(64))
        .RequiredColumn("signed_at", Bigint());
    plan.CreateIndex("idx_org_signatures_record", "org_signatures", {"record"});
}
LIGHTWEIGHT_SQL_MIGRATION(20261228000001, "Create jobs and job_schedules") {
    // The columns the job store is asked by, and the whole row as JSON in `record`.
    plan.CreateTableIfNotExists("jobs")
        .PrimaryKey("id", Varchar(64))
        .RequiredColumn("principal", Varchar(255))
        .Column("dedup_key", Varchar(256))
        .RequiredColumn("lane", Varchar(1024))
        .RequiredColumn("state", Integer())
        .RequiredColumn("begun", Integer())
        .RequiredColumn("created_at", Bigint())
        .RequiredColumn("ready_at", Bigint())
        .Column("expires_at", Bigint())
        .RequiredColumn("schedule", Varchar(255))
        .RequiredColumn("model", Varchar(255))
        .RequiredColumn("action", Varchar(255))
        .RequiredColumn("record", Text());
    // A key queues one job of a principal: `dedup_key` is NULL for a job without one, which the index does not
    // compare.
    plan.CreateUniqueIndex("idx_jobs_principal_dedup", "jobs", {"principal", "dedup_key"});
    plan.CreateIndex("idx_jobs_state_ready", "jobs", {"state", "ready_at"});
    plan.CreateIndex("idx_jobs_lane", "jobs", {"lane"});
    plan.CreateTableIfNotExists("job_schedules")
        .PrimaryKey("id", Varchar(128))
        .RequiredColumn("last_at", Bigint())
        .RequiredColumn("paused", Integer());
}
// NOLINTEND(bugprone-throwing-static-initialization,cert-err58-cpp,misc-use-internal-linkage,misc-use-anonymous-namespace,cppcoreguidelines-avoid-non-const-global-variables)
