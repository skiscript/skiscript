#include "kv_leveldb.h"
#include "builtins_support.h"

#include "ast.h"
#include "builtin_ids.h"
#include "runtime_state.h"
#include "valuetype.h"

#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#ifdef SKI_ENABLE_LEVELDB
#include <leveldb/db.h>
#include <leveldb/iterator.h>
#include <leveldb/options.h>
#include <leveldb/write_batch.h>
#endif

namespace {

struct leveldb_store {
    std::mutex mutex;
    bool closed = false;
#ifdef SKI_ENABLE_LEVELDB
    std::unique_ptr<leveldb::DB> db;
#endif
};

#ifdef SKI_ENABLE_LEVELDB
const native_type kLevelDbType = {
    "kv_leveldb",
    [](const void *) { return std::string("<kv_leveldb>"); },
    nullptr,
    nullptr,
    nullptr,
    nullptr,
};
#endif

using ski::builtins_internal::dict_set;

#ifdef SKI_ENABLE_LEVELDB

bool leveldb_store_from_value(struct value_t *value,
                              std::shared_ptr<leveldb_store> &out) {
    if (!value || value->type != T_userdata) {
        yyerror("std.kv leveldb expects a store handle");
        return false;
    }
    userdata_value_t *userdata = (userdata_value_t *)value;
    if (userdata->meta != &kLevelDbType) {
        yyerror("std.kv leveldb expects a store handle");
        return false;
    }
    out = std::static_pointer_cast<leveldb_store>(userdata->data);
    if (!out || out->closed) {
        yyerror("std.kv leveldb store is closed");
        return false;
    }
    if (!out->db) {
        yyerror("std.kv leveldb store is closed");
        return false;
    }
    return true;
}

bool leveldb_bytes(struct value_t *value, std::string &out,
                   const char *what) {
    if (!value) {
        yyerror("std.kv leveldb %s must be bytes or string", what);
        return false;
    }
    if (value->type == T_bytes) {
        out = ((bytes_value_t *)value)->value.read();
        return true;
    }
    if (value->type == T_string) {
        out = ((string_value_t *)value)->value;
        return true;
    }
    yyerror("std.kv leveldb %s must be bytes or string", what);
    return false;
}

#endif // SKI_ENABLE_LEVELDB

#ifndef SKI_ENABLE_LEVELDB
struct value_t *leveldb_unavailable(const char *name) {
    yyerror("std.kv: LevelDB backend is not enabled (%s)", name);
    return nullptr;
}
#endif

} // namespace

struct value_t *call_kv_leveldb_builtin(
    int functype, const std::vector<struct value_t *> &args) {
#ifdef SKI_ENABLE_LEVELDB
    switch (functype) {
        case B_kv_leveldb_available:
            if (!args.empty()) {
                yyerror("std._kv_leveldb.available expects no arguments");
                return nullptr;
            }
            return newboolval(true);
        case B_kv_leveldb_open: {
            if (args.size() < 1 || args.size() > 2 ||
                !args[0] || args[0]->type != T_string) {
                yyerror("std._kv_leveldb.open expects path and optional options");
                return nullptr;
            }
            if (args.size() == 2 && args[1] &&
                args[1]->type != T_dict && args[1]->type != T_null) {
                yyerror("std._kv_leveldb.open options must be a dict");
                return nullptr;
            }
            bool create_if_missing = true;
            if (args.size() == 2 && args[1] && args[1]->type == T_dict) {
                for (const auto &item :
                     ((dict_value_t *)args[1])->payload->items) {
                    if (!item.first || item.first->type != T_string)
                        continue;
                    if (std::string(((string_value_t *)item.first)->value) !=
                        "create_if_missing")
                        continue;
                    if (!item.second || item.second->type != T_bool) {
                        yyerror("std._kv_leveldb.open create_if_missing must "
                                "be a bool");
                        return nullptr;
                    }
                    create_if_missing =
                        ((bool_value_t *)item.second)->value;
                }
            }
            std::string path = ((string_value_t *)args[0])->value;
            if (path.empty()) {
                yyerror("std._kv_leveldb.open path must not be empty");
                return nullptr;
            }
            path = thread_resolve_path(path);
            leveldb::Options options;
            options.create_if_missing = create_if_missing;
            leveldb::DB *db = nullptr;
            const leveldb::Status status =
                leveldb::DB::Open(options, path, &db);
            if (!status.ok()) {
                yyerror("std._kv_leveldb.open: %s",
                        status.ToString().c_str());
                return nullptr;
            }
            auto state = std::make_shared<leveldb_store>();
            state->db.reset(db);
            return newuserdataval(&kLevelDbType, state);
        }
        case B_kv_leveldb_put: {
            if (args.size() != 3) {
                yyerror("std._kv_leveldb.put expects store, key and value");
                return nullptr;
            }
            std::shared_ptr<leveldb_store> state;
            if (!leveldb_store_from_value(args[0], state))
                return nullptr;
            std::string key;
            std::string value;
            if (!leveldb_bytes(args[1], key, "key") ||
                !leveldb_bytes(args[2], value, "value"))
                return nullptr;
            std::lock_guard<std::mutex> lock(state->mutex);
            const leveldb::Status status =
                state->db->Put(leveldb::WriteOptions(), key, value);
            if (!status.ok()) {
                yyerror("std._kv_leveldb.put: %s",
                        status.ToString().c_str());
                return nullptr;
            }
            return newintval(1);
        }
        case B_kv_leveldb_get: {
            if (args.size() != 2) {
                yyerror("std._kv_leveldb.get expects store and key");
                return nullptr;
            }
            std::shared_ptr<leveldb_store> state;
            if (!leveldb_store_from_value(args[0], state))
                return nullptr;
            std::string key;
            if (!leveldb_bytes(args[1], key, "key"))
                return nullptr;
            std::string value;
            std::lock_guard<std::mutex> lock(state->mutex);
            const leveldb::Status status =
                state->db->Get(leveldb::ReadOptions(), key, &value);
            if (status.IsNotFound())
                return newnull();
            if (!status.ok()) {
                yyerror("std._kv_leveldb.get: %s",
                        status.ToString().c_str());
                return nullptr;
            }
            return newbytesval(value);
        }
        case B_kv_leveldb_delete: {
            if (args.size() != 2) {
                yyerror("std._kv_leveldb.delete expects store and key");
                return nullptr;
            }
            std::shared_ptr<leveldb_store> state;
            if (!leveldb_store_from_value(args[0], state))
                return nullptr;
            std::string key;
            if (!leveldb_bytes(args[1], key, "key"))
                return nullptr;
            std::string ignored;
            std::lock_guard<std::mutex> lock(state->mutex);
            const leveldb::Status found =
                state->db->Get(leveldb::ReadOptions(), key, &ignored);
            if (found.IsNotFound())
                return newintval(0);
            if (!found.ok()) {
                yyerror("std._kv_leveldb.delete: %s",
                        found.ToString().c_str());
                return nullptr;
            }
            const leveldb::Status status =
                state->db->Delete(leveldb::WriteOptions(), key);
            if (!status.ok()) {
                yyerror("std._kv_leveldb.delete: %s",
                        status.ToString().c_str());
                return nullptr;
            }
            return newintval(1);
        }
        case B_kv_leveldb_has: {
            if (args.size() != 2) {
                yyerror("std._kv_leveldb.has expects store and key");
                return nullptr;
            }
            std::shared_ptr<leveldb_store> state;
            if (!leveldb_store_from_value(args[0], state))
                return nullptr;
            std::string key;
            if (!leveldb_bytes(args[1], key, "key"))
                return nullptr;
            std::string ignored;
            std::lock_guard<std::mutex> lock(state->mutex);
            const leveldb::Status status =
                state->db->Get(leveldb::ReadOptions(), key, &ignored);
            if (status.IsNotFound())
                return newboolval(false);
            if (!status.ok()) {
                yyerror("std._kv_leveldb.has: %s",
                        status.ToString().c_str());
                return nullptr;
            }
            return newboolval(true);
        }
        case B_kv_leveldb_scan: {
            if (args.size() != 3 || !args[2] ||
                args[2]->type != T_int ||
                ((int_value_t *)args[2])->value < 0) {
                yyerror("std._kv_leveldb.scan expects store, prefix and "
                        "non-negative limit");
                return nullptr;
            }
            std::shared_ptr<leveldb_store> state;
            if (!leveldb_store_from_value(args[0], state))
                return nullptr;
            std::string prefix;
            if (!leveldb_bytes(args[1], prefix, "prefix"))
                return nullptr;
            const long long limit = ((int_value_t *)args[2])->value;
            std::lock_guard<std::mutex> lock(state->mutex);
            std::unique_ptr<leveldb::Iterator> it(
                state->db->NewIterator(leveldb::ReadOptions()));
            if (prefix.empty())
                it->SeekToFirst();
            else
                it->Seek(prefix);
            struct list_value_t *list = newlistval();
            long long count = 0;
            while (it->Valid()) {
                const leveldb::Slice key = it->key();
                if (!prefix.empty() &&
                    (key.size() < prefix.size() ||
                     std::memcmp(key.data(), prefix.data(),
                                 prefix.size()) != 0))
                    break;
                if (limit > 0 && count >= limit)
                    break;
                struct dict_value_t *item = newdictval();
                dict_set((struct value_t *)item, "key",
                         newbytesval(std::string(key.data(), key.size())));
                const leveldb::Slice value = it->value();
                dict_set((struct value_t *)item, "value",
                         newbytesval(std::string(value.data(),
                                                value.size())));
                list->payload->items.push_back((struct value_t *)item);
                ++count;
                it->Next();
            }
            const leveldb::Status status = it->status();
            if (!status.ok()) {
                freeval((struct value_t *)list);
                yyerror("std._kv_leveldb.scan: %s",
                        status.ToString().c_str());
                return nullptr;
            }
            return (struct value_t *)list;
        }
        case B_kv_leveldb_count: {
            if (args.size() != 1) {
                yyerror("std._kv_leveldb.count expects store");
                return nullptr;
            }
            std::shared_ptr<leveldb_store> state;
            if (!leveldb_store_from_value(args[0], state))
                return nullptr;
            std::lock_guard<std::mutex> lock(state->mutex);
            std::unique_ptr<leveldb::Iterator> it(
                state->db->NewIterator(leveldb::ReadOptions()));
            long long count = 0;
            for (it->SeekToFirst(); it->Valid(); it->Next())
                ++count;
            const leveldb::Status status = it->status();
            if (!status.ok()) {
                yyerror("std._kv_leveldb.count: %s",
                        status.ToString().c_str());
                return nullptr;
            }
            return newintval(count);
        }
        case B_kv_leveldb_clear: {
            if (args.size() != 1) {
                yyerror("std._kv_leveldb.clear expects store");
                return nullptr;
            }
            std::shared_ptr<leveldb_store> state;
            if (!leveldb_store_from_value(args[0], state))
                return nullptr;
            std::lock_guard<std::mutex> lock(state->mutex);
            std::unique_ptr<leveldb::Iterator> it(
                state->db->NewIterator(leveldb::ReadOptions()));
            leveldb::WriteBatch batch;
            long long count = 0;
            for (it->SeekToFirst(); it->Valid(); it->Next()) {
                batch.Delete(it->key());
                ++count;
            }
            const leveldb::Status iter_status = it->status();
            if (!iter_status.ok()) {
                yyerror("std._kv_leveldb.clear: %s",
                        iter_status.ToString().c_str());
                return nullptr;
            }
            const leveldb::Status status =
                state->db->Write(leveldb::WriteOptions(), &batch);
            if (!status.ok()) {
                yyerror("std._kv_leveldb.clear: %s",
                        status.ToString().c_str());
                return nullptr;
            }
            return newintval(count);
        }
        case B_kv_leveldb_close: {
            if (args.size() != 1) {
                yyerror("std._kv_leveldb.close expects store");
                return nullptr;
            }
            if (!args[0] || args[0]->type != T_userdata ||
                ((userdata_value_t *)args[0])->meta != &kLevelDbType) {
                yyerror("std._kv_leveldb.close expects a store handle");
                return nullptr;
            }
            auto state = std::static_pointer_cast<leveldb_store>(
                ((userdata_value_t *)args[0])->data);
            if (!state)
                return newboolval(false);
            std::lock_guard<std::mutex> lock(state->mutex);
            if (!state->closed) {
                state->db.reset();
                state->closed = true;
            }
            return newboolval(true);
        }
        default:
            yyerror("unknown std._kv_leveldb function");
            return nullptr;
    }
#else
    switch (functype) {
        case B_kv_leveldb_available:
            if (!args.empty()) {
                yyerror("std._kv_leveldb.available expects no arguments");
                return nullptr;
            }
            return newboolval(false);
        case B_kv_leveldb_open:
            return leveldb_unavailable("open");
        case B_kv_leveldb_put:
            return leveldb_unavailable("put");
        case B_kv_leveldb_get:
            return leveldb_unavailable("get");
        case B_kv_leveldb_delete:
            return leveldb_unavailable("delete");
        case B_kv_leveldb_has:
            return leveldb_unavailable("has");
        case B_kv_leveldb_scan:
            return leveldb_unavailable("scan");
        case B_kv_leveldb_count:
            return leveldb_unavailable("count");
        case B_kv_leveldb_clear:
            return leveldb_unavailable("clear");
        case B_kv_leveldb_close:
            return leveldb_unavailable("close");
        default:
            yyerror("unknown std._kv_leveldb function");
            return nullptr;
    }
#endif
}
