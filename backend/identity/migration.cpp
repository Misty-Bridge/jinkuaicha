#include "internal.hpp"
#include "migration.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <map>
#include <optional>
#include <vector>

namespace jkc::identity {
namespace {
using Opt=std::optional<std::string>;
void keys(const Json& in,std::initializer_list<const char*> fields) {
    require(in.is_object() && in.size()==fields.size());
    for (auto k:fields) require(in.contains(k));
}
Opt optional(const Json& j,const char* field) {
    if (j.at(field).is_null()) return std::nullopt;
    return str(j,field);
}
Opt date(const Json& j,const char* field) {
    auto v=optional(j,field);
    if (!v) return v;
    auto& s=*v;
    require(s.size()>=20 && s.size()<=35 && s[4]=='-' && s[7]=='-' &&
      (s[10]=='T' || s[10]==' ') && s[13]==':' && s[16]==':' &&
      (s.ends_with("Z") || (s.size()>=25 &&
        (s[s.size()-6]=='+' || s[s.size()-6]=='-') && s[s.size()-3]==':')));
    auto decimal=[&](size_t pos,size_t len) {
        int value=0;
        for (char c:std::string_view(s).substr(pos,len)) {
            require(c>='0' && c<='9');
            value=value*10+(c-'0');
        }
        return value;
    };
    const int yyyy=decimal(0,4);
    const auto day=std::chrono::year(yyyy)/decimal(5,2)/decimal(8,2);
    require(yyyy>0 && day.ok() && decimal(11,2)<24 && decimal(14,2)<60 && decimal(17,2)<60);
    const auto tz=s.size()-(s.ends_with("Z")?1:6);
    if (tz>19) {
        require(s[19]=='.' && tz>=21 && tz<=26);
        decimal(20,tz-20);
    }
    if (!s.ends_with("Z")) {
        const int hour=decimal(tz+1,2),minute=decimal(tz+4,2);
        require(hour<=14 && minute<60 && (hour!=14 || minute==0));
    }
    return v;
}
std::string png_hex(std::string_view raw,bool decode) {
    if(decode) {
        require(raw.size()<=2400000 && raw.size()%2==0);
        auto digit=[](char c) {
            if(c>='0' && c<='9')return c-'0';
            require(c>='a' && c<='f');
            return c-'a'+10;
        };
        std::string binary;
        binary.reserve(raw.size()/2);
        for(size_t n=0;n<raw.size();n+=2)
            binary.push_back(static_cast<char>(16*digit(raw[n])+digit(raw[n+1])));
        return png_hex(cleaned_png(binary),false);
    }
    constexpr auto alphabet="0123456789abcdef";
    std::string v;
    v.reserve(raw.size()*2);
    for(unsigned char c:raw){v+=alphabet[c>>4];v+=alphabet[c&15];}
    return v;
}
struct Row {
    std::string id,email,name,role,status,state,mark;
    Opt login,created,credential,avatar;
    Json profile;
    std::map<std::string,Opt> favorites;
    explicit Row(const Json& rec) {
        const bool carries_image=rec.contains("avatar_png_hex");
        if(carries_image)keys(rec,{"profile","confirmed","credential","avatar_png_hex"});
        else keys(rec,{"profile","confirmed","credential"});
        const auto& u=rec.at("profile");
        keys(u,{"id","email","nickname","role","status","avatar_ref","created_at","last_login",
                "fund_favorites","user_watchlist","settings"});
        id=str(u,"id");
        require(valid_uuid(id) && id!="00000000-0000-0000-0000-000000000000");
        email=normalize_email(str(u,"email"));
        name=nickname(u.at("nickname"));
        role=str(u,"role");
        status=str(u,"status");
        require((role=="user" || role=="admin") && (status=="active" || status=="banned"));
        login=date(u,"last_login");
        created=date(u,"created_at");
        credential=optional(rec,"credential");
        require(rec.at("confirmed").is_boolean() && rec.at("confirmed")==credential.has_value());
        if (credential) require(legacy_password(*credential));
        state=status=="banned"?"banned":credential?"active":"pending";
        if (!u.at("settings").is_null()) {
            check_settings(u.at("settings"));
            require(u.at("settings").dump().size()<=32768);
        }
        require(u.at("fund_favorites").is_array() && u.at("fund_favorites").size()<=10000 &&
                u.at("user_watchlist").is_array() && u.at("user_watchlist").empty());
        for (const auto& f:u.at("fund_favorites")) {
            keys(f,{"fund_code","added_at"});
            auto code=str(f,"fund_code");
            require(valid_code(code) && favorites.emplace(code,date(f,"added_at")).second);
        }
        auto ref=optional(u,"avatar_ref");
        require(ref.has_value()==carries_image);
        if(ref) {
            // No URL fetch or arbitrary file paths. An authorised source exporter
            // must provide the actual bounded PNG in the protected stream.
            require(!ref->empty() && ref->size()<=512 && ref->find_first_of("?#\r\n")==ref->npos);
            avatar=png_hex(str(rec,"avatar_png_hex"),true);
        }
        profile=u;
        profile["email"]=email;
        if (ref) profile["avatar_ref"]="migrated";
        // Never store raw proof material in the projection. This marker is
        // private to the staging role and is never returned in diagnostics.
        mark=digest(rec.dump());
    }
};
struct Bundle {
    unsigned verified=0, favorites=0, owners=0, settings=0, admins=0, banned=0, avatars=0;
    std::map<std::string,Row> rows;
    std::string revision;
    explicit Bundle(const Json& input) {
        keys(input,{"users","profiles","verified","favorites","owners","settings","mfa","rows"});
        require(input.at("rows").is_array() && !input.at("rows").empty() && input.at("rows").size()<=5000);
        std::set<std::string> names;
        for (const auto& in:input.at("rows")) {
            Row row(in);
            require(names.insert(row.email).second);
            verified+=row.credential.has_value();
            favorites+=row.favorites.size();
            owners+=!row.favorites.empty();
            settings+=!row.profile.at("settings").is_null();
            admins+=row.role=="admin";
            banned+=row.status=="banned";
            avatars+=row.avatar.has_value();
            auto id=row.id;
            require(rows.emplace(id,std::move(row)).second);
        }
        auto count=[&](const char* field,size_t n) {
            const auto& val=input.at(field);
            require(val.is_number_integer() && val==n);
        };
        count("users",rows.size());
        count("profiles",rows.size());
        count("verified",verified);
        count("favorites",favorites);
        count("owners",owners);
        count("settings",settings);
        count("mfa",0);
        std::string marks;
        for(const auto& [id,row]:rows)marks+=row.mark;
        revision=digest(marks);
    }
    std::string totals() const {
        return std::to_string(rows.size())+","+std::to_string(verified)+","+std::to_string(favorites)+","+
          std::to_string(owners)+","+std::to_string(settings)+","+std::to_string(admins)+","+
          std::to_string(banned)+","+std::to_string(avatars);
    }
};
Json items(const Row& row) {
    Json fav=Json::array();
    for (const auto& [code,at]:row.favorites)fav.push_back({{"fund_code",code},{"added_at",at?Json(*at):Json(nullptr)}});
    return fav;
}
void store_row(Connection& db,const Row& row) {
    require(db.exec(R"SQL(
        INSERT INTO jkc_identity.accounts AS target(id,email,nickname,password_hash,state,last_login,created_at)
        VALUES($1,$2,$3,$4,$5,$6,$7)
        ON CONFLICT(id) DO UPDATE SET email=excluded.email,nickname=excluded.nickname,
            password_hash=excluded.password_hash,state=excluded.state,last_login=excluded.last_login,
            created_at=excluded.created_at,avatar_id=NULL
        WHERE target.role='user')SQL",
       {row.id,row.email,row.name,row.credential,row.state,row.login,row.created}).affected()==1);
    db.exec(R"SQL(
        INSERT INTO jkc_identity.legacy(account_id,source,source_role,source_status,snapshot,confirmed,source_revision)
        VALUES($1,'supabase+backend-v2',$2,$3,$4::jsonb,$5,decode($6,'hex'))
        ON CONFLICT(account_id) DO UPDATE SET source_role=excluded.source_role,
          source_status=excluded.source_status,snapshot=excluded.snapshot,confirmed=excluded.confirmed,
          source_revision=excluded.source_revision,imported_at=clock_timestamp())SQL",
       {row.id,row.role,row.status,row.profile.dump(),row.credential?"true":"false",row.mark});
    db.exec("DELETE FROM jkc_identity.watchlist WHERE account_id=$1",{row.id});
    if(!row.favorites.empty()) {
        auto added=db.exec(R"SQL(INSERT INTO jkc_identity.watchlist(account_id,fund_code,added_at)
             SELECT $1,r.fund_code,coalesce(r.added_at,clock_timestamp())
             FROM jsonb_to_recordset($2::jsonb) r(fund_code text,added_at timestamptz)
             ORDER BY fund_code)SQL",{row.id,items(row).dump()});
        require(added.affected()==row.favorites.size());
    }
    db.exec("DELETE FROM jkc_identity.settings WHERE account_id=$1",{row.id});
    if (!row.profile.at("settings").is_null())
        db.exec("INSERT INTO jkc_identity.settings(account_id,prefs) VALUES($1,$2::jsonb)",
          {row.id,row.profile.at("settings").dump()});
    db.exec("DELETE FROM jkc_identity.avatars WHERE account_id=$1",{row.id});
    if (row.avatar) {
        db.exec(R"SQL(WITH item AS (INSERT INTO jkc_identity.avatars (account_id,object_id,png)
            VALUES($1,gen_random_uuid(),decode($2,'hex')) RETURNING object_id)
            UPDATE jkc_identity.accounts SET avatar_id=item.object_id FROM item WHERE id=$1)SQL",{row.id,row.avatar});
    }
}
void compare(Connection& db,const Row& row) {
    auto test=db.exec(R"SQL(SELECT 1 FROM jkc_identity.accounts a
       JOIN jkc_identity.legacy l ON l.account_id=a.id
       LEFT JOIN jkc_identity.settings s ON s.account_id=a.id
       LEFT JOIN jkc_identity.avatars v ON v.account_id=a.id
       WHERE a.id=$1 AND a.email=$2 AND a.nickname=$3 AND a.password_hash IS NOT DISTINCT FROM $4
         AND a.state=$5 AND a.role='user' AND a.last_login IS NOT DISTINCT FROM $6::timestamptz
         AND a.created_at IS NOT DISTINCT FROM $7::timestamptz
         AND l.confirmed=($4 IS NOT NULL) AND l.source_revision=decode($8,'hex')
         AND l.source_role=($9::jsonb->>'role')
         AND l.source_status=($9::jsonb->>'status')
         AND l.snapshot=$9::jsonb AND s.prefs IS NOT DISTINCT FROM $10::jsonb
         AND v.object_id IS NOT DISTINCT FROM a.avatar_id AND v.png IS NOT DISTINCT FROM decode($11,'hex')
         AND NOT EXISTS(
           SELECT 1 FROM jsonb_to_recordset($12::jsonb) f(fund_code text,added_at timestamptz)
           FULL JOIN (SELECT fund_code,added_at FROM jkc_identity.watchlist WHERE account_id=$1) w
           ON w.fund_code=f.fund_code WHERE w.fund_code IS NULL OR f.fund_code IS NULL
               OR (f.added_at IS NOT NULL AND w.added_at<>f.added_at)
         ))SQL",{row.id,row.email,row.name,row.credential,row.state,row.login,row.created,row.mark,row.profile.dump(),
             row.profile.at("settings").is_null()?Opt{}:Opt(row.profile.at("settings").dump()),
             row.avatar,items(row).dump()});
    require(test.size()==1,409);
}
} // namespace

Json stage(Pool& pool,Json input,ImportMode mode,std::string_view expected,unsigned generation) {
    Bundle src(input);
    input.clear();
    const bool mutating=mode!=ImportMode::check;
    if(mutating) require(src.totals()==expected,409);
    auto db=pool.acquire();
    Transaction tx(db);
    if(mutating)db.exec("SET TRANSACTION ISOLATION LEVEL SERIALIZABLE");
    else db.exec("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ READ ONLY");
    db.exec("SET LOCAL lock_timeout='250ms'");
    db.exec("SET LOCAL statement_timeout='3s'");
    if(mutating)require(db.exec("SELECT pg_try_advisory_xact_lock(183562,8) AS ok").get(0,"ok")=="t",409);
    // No merge with an active installation, a previously sealed snapshot or
    // any real application state. Always retain the previous cold database.
    auto current=db.exec("SELECT generation,encode(revision,'hex') AS mark,sealed FROM jkc_identity.import_state");
    require(current.size()<=1 && (current.empty() || current.get(0,"sealed")=="f"),409);
    const auto previous=current.empty()?0u:static_cast<unsigned>(std::stoul(current.get(0,"generation")));
    if(mutating) require(generation==previous,409);
    auto clean=db.exec(R"SQL(SELECT NOT (
        EXISTS (SELECT FROM jkc_identity.sessions) OR EXISTS (SELECT FROM jkc_identity.enrollment)
        OR EXISTS (SELECT FROM jkc_identity.recovery) OR EXISTS (SELECT FROM jkc_identity.audit)
        OR EXISTS (SELECT FROM jkc_identity.account_closures) OR EXISTS (SELECT FROM jkc_identity.mail_health)
        OR EXISTS (SELECT FROM jkc_identity.throttle)) AS empty)SQL");
    require(clean.get(0,"empty")=="t",409);
    auto target=db.exec(R"SQL(SELECT a.id, a.role,l.source,l.confirmed,encode(l.source_revision,'hex') AS mark
            FROM jkc_identity.accounts a LEFT JOIN jkc_identity.legacy l ON a.id=l.account_id
            ORDER BY a.id LIMIT 5001)SQL");
    require((previous>0)==!target.empty(),409);
    std::map<std::string,std::string> known;
    std::string pre;
    for (size_t i=0;i<target.size();++i) {
        auto id=target.get(i,"id"),mark=target.get(i,"mark");
        require(src.rows.contains(id) && target.get(i,"role")=="user" &&
          target.get(i,"source")=="supabase+backend-v2" && token_shape(mark),409);
        // A lost confirmation must not be treated as a fresh, mergeable identity.
        require(target.get(i,"confirmed")!="t" || src.rows.at(id).credential,409);
        pre+=mark;
        known.emplace(id,mark);
    }
    require(current.empty() || digest(pre)==current.get(0,"mark"),409);
    size_t added=0,changed=0;
    for (const auto& [id,row]:src.rows) {
        const bool fresh=!known.contains(id);
        const bool dirty=fresh || known.at(id)!=row.mark;
        if (fresh)++added;
        else if(dirty)++changed;
        if(dirty && mode==ImportMode::apply)store_row(db,row);
        if(!dirty || mode==ImportMode::apply)compare(db,row);
    }
    const bool edited=added || changed;
    if(mode==ImportMode::seal) {
        require(!edited && previous>0 && current.get(0,"mark")==src.revision,409);
        require(db.exec("UPDATE jkc_identity.import_state SET sealed=true,changed_at=clock_timestamp() WHERE NOT sealed").affected()==1);
    }
    if(mode==ImportMode::apply && edited) {
        db.exec(R"SQL(INSERT INTO jkc_identity.import_state(singleton,revision,generation)
              VALUES(true,decode($1,'hex'),1)
              ON CONFLICT(singleton) DO UPDATE SET generation=jkc_identity.import_state.generation+1,
              revision=excluded.revision,changed_at=clock_timestamp() WHERE NOT jkc_identity.import_state.sealed)SQL",
           {src.revision});
    }
    if(mutating)tx.commit(); else tx.rollback();
    return {{"users",src.rows.size()},{"verified",src.verified},{"pending",src.rows.size()-src.verified},
        {"favorites",src.favorites},{"owners",src.owners},{"settings",src.settings},{"avatars",src.avatars},
        {"source_admins",src.admins},{"banned",src.banned},{"added",added},{"changed",changed},
        {"generation",previous+(mode==ImportMode::apply && edited)},{"sealed",mode==ImportMode::seal}};
}
} // namespace jkc::identity
