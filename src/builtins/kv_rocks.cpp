#include "kv_rocks.h"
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

#ifdef SKI_ENABLE_ROCKSDB
#include <rocksdb/db.h>
#include <rocksdb/options.h>
#include <rocksdb/write_batch.h>
#endif

namespace {

struct rocks_store {
    std::mutex mutex;
    bool closed = false;
#ifdef SKI_ENABLE_ROCKSDB
    std::unique_ptr<rocksdb::DB> db;
#endif
};

using ski::builtins_internal::dict_set;

#ifdef SKI_ENABLE_ROCKSDB

const native_type kRocksType = {
    "kv_rocks",
    [](const void *) { return std::string("<kv_rocks>"); },
    nullptr,
    nullptr,
    nullptr,
    nullptr,
};

bool rocks_store_from_value(struct value_t *value,
                            std::shared_ptr<rocks_store> &out) {
    if (!value || value->type != T_userdata) {
        yyerror("std.kv rocksdb expects a store handle");
        return false;
    }
    userdata_value_t *userdata = (userdata_value_t *)value;
    if (userdata->meta != &kRocksType) {
        yyerror("std.kv rocksdb expects a store handle");
        return false;
    }
    out = std::static_pointer_cast<rocks_store>(userdata->data);
    if (!out || out->closed) {
        yyerror("std.kv rocksdb store is closed");
        return false;
    }
    if (!out->db) {
        yyerror("std.kv rocksdb store is closed");
        return false;
    }
    return true;
}

bool rocks_bytes(struct value_t *value, std::string &out,
                 const char *what) {
    if (!value) {
        yyerror("std.kv rocksdb %s must be bytes or string", what);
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
    yyerror("std.kv rocksdb %s must be bytes or string", what);
    return false;
}

#endif // SKI_ENABLE_ROCKSDB

#ifndef SKI_ENABLE_ROCKSDB
struct value_t *rocks_unavailable(const char *name) {
    yyerror("std.kv: RocksDB backend is not enabled (%s)", name);
    return nullptr;
}
#endif

} // namespace

struct value_t *call_kv_rocks_builtin(
    int functype, const std::vector<struct value_t *> &args) {
#ifdef SKI_ENABLE_ROCKSDB
    switch (functype) {
        case B_kv_rocks_available:
            if (!args.empty()) {
                yyerror("std._kv_rocks.available expects no arguments");
                return nullptr;
            }
            return newboolval(true);
        case B_kv_rocks_open: {
            if (args.size() < 1 || args.size() > 2 ||
                !args[0] || args[0]->type != T_string) {
                yyerror("std._kv_rocks.open expects path and optional options");
                return nullptr;
            }
            if (args.size() == 2 && args[1] &&
                args[1]->type != T_dict && args[1]->type != T_null) {
                yyerror("std._kv_rocks.open options must be a dict");
                return nullptr;
            }
            bool create_if_missing = true;
            if (args.size() == 2 && args[1] && args[1]->type == T_dict) {
                struct value_t *value = nullptr;
                for (const auto &item :
                     ((dict_value_t *)args[1])->payload->items) {
                    if (!item.first || item.first->type != T_string)
                        continue;
                    if (std::string(((string_value_t *)item.first)->value) !=
                        "create_if_missing")
                        continue;
                    if (!item.second || item.second->type != T_bool) {
                        yyerror("std._kv_rocks.open create_if_missing must "
                                "be a bool");
                        return nullptr;
                    }
                    create_if_missing =
                        ((bool_value_t *)item.second)->value;
                    value = item.second;
                }
                (void)value;
            }
            std::string path = ((string_value_t *)args[0])->value;
            if (path.empty()) {
                yyerror("std._kv_rocks.open path must not be empty");
                return nullptr;
            }
            path = thread_resolve_path(path);
            rocksdb::Options options;
            options.create_if_missing = create_if_missing;
            rocksdb::DB *db = nullptr;
            const rocksdb::Status status =
                rocksdb::DB::Open(options, path, &db);
            if (!status.ok()) {
                yyerror("std._kv_rocks.open: %s",
                        status.ToString().c_str());
                return nullptr;
            }
            auto state = std::make_shared<rocks_store>();
            state->db.reset(db);
            return newuserdataval(&kRocksType, state);
        }
        case B_kv_rocks_put: {
            if (args.size() != 3) {
                yyerror("std._kv_rocks.put expects store, key and value");
                return nullptr;
            }
            std::shared_ptr<rocks_store> state;
            if (!rocks_store_from_value(args[0], state))
                return nullptr;
            std::string key;
            std::string value;
            if (!rocks_bytes(args[1], key, "key") ||
                !rocks_bytes(args[2], value, "value"))
                return nullptr;
            std::lock_guard<std::mutex> lock(state->mutex);
            const rocksdb::Status status =
                state->db->Put(rocksdb::WriteOptions(), key, value);
            if (!status.ok()) {
                yyerror("std._kv_rocks.put: %s", status.ToString().c_str());
                return nullptr;
            }
            return newintval(1);
        }
        case B_kv_rocks_get: {
            if (args.size() != 2) {
                yyerror("std._kv_rocks.get expects store and key");
                return nullptr;
            }
            std::shared_ptr<rocks_store> state;
            if (!rocks_store_from_value(args[0], state))
                return nullptr;
            std::string key;
            if (!rocks_bytes(args[1], key, "key"))
                return nullptr;
            std::string value;
            std::lock_guard<std::mutex> lock(state->mutex);
            const rocksdb::Status status =
                state->db->Get(rocksdb::ReadOptions(), key, &value);
            if (status.IsNotFound())
                return newnull();
            if (!status.ok()) {
                yyerror("std._kv_rocks.get: %s", status.ToString().c_str());
                return nullptr;
            }
            return newbytesval(value);
        }
        case B_kv_rocks_delete: {
            if (args.size() != 2) {
                yyerror("std._kv_rocks.delete expects store and key");
                return nullptr;
            }
            std::shared_ptr<rocks_store> state;
            if (!rocks_store_from_value(args[0], state))
                return nullptr;
            std::string key;
            if (!rocks_bytes(args[1], key, "key"))
                return nullptr;
            std::string ignored;
            std::lock_guard<std::mutex> lock(state->mutex);
            const rocksdb::Status found =
                state->db->Get(rocksdb::ReadOptions(), key, &ignored);
            if (found.IsNotFound())
                return newintval(0);
            if (!found.ok()) {
                yyerror("std._kv_rocks.delete: %s",
                        found.ToString().c_str());
                return nullptr;
            }
            const rocksdb::Status status =
                state->db->Delete(rocksdb::WriteOptions(), key);
            if (!status.ok()) {
                yyerror("std._kv_rocks.delete: %s",
                        status.ToString().c_str());
                return nullptr;
            }
            return newintval(1);
        }
        case B_kv_rocks_has: {
            if (args.size() != 2) {
                yyerror("std._kv_rocks.has expects store and key");
                return nullptr;
            }
            std::shared_ptr<rocks_store> state;
            if (!rocks_store_from_value(args[0], state))
                return nullptr;
            std::string key;
            if (!rocks_bytes(args[1], key, "key"))
                return nullptr;
            std::string ignored;
            std::lock_guard<std::mutex> lock(state->mutex);
            const rocksdb::Status status =
                state->db->Get(rocksdb::ReadOptions(), key, &ignored);
            if (status.IsNotFound())
                return newboolval(false);
            if (!status.ok()) {
                yyerror("std._kv_rocks.has: %s", status.ToString().c_str());
                return nullptr;
            }
            return newboolval(true);
        }
        case B_kv_rocks_scan: {
            if (args.size() != 3 || !args[2] ||
                args[2]->type != T_int ||
                ((int_value_t *)args[2])->value < 0) {
                yyerror("std._kv_rocks.scan expects store, prefix and "
                        "non-negative limit");
                return nullptr;
            }
            std::shared_ptr<rocks_store> state;
            if (!rocks_store_from_value(args[0], state))
                return nullptr;
            std::string prefix;
            if (!rocks_bytes(args[1], prefix, "prefix"))
                return nullptr;
            const long long limit = ((int_value_t *)args[2])->value;
            std::lock_guard<std::mutex> lock(state->mutex);
            std::unique_ptr<rocksdb::Iterator> it(
                state->db->NewIterator(rocksdb::ReadOptions()));
            if (prefix.empty())
                it->SeekToFirst();
            else
                it->Seek(prefix);
            struct list_value_t *list = newlistval();
            long long count = 0;
            while (it->Valid()) {
                const rocksdb::Slice key = it->key();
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
                const rocksdb::Slice value = it->value();
                dict_set((struct value_t *)item, "value",
                         newbytesval(std::string(value.data(),
                                                value.size())));
                list->payload->items.push_back((struct value_t *)item);
                ++count;
                it->Next();
            }
            const rocksdb::Status status = it->status();
            if (!status.ok()) {
                freeval((struct value_t *)list);
                yyerror("std._kv_rocks.scan: %s",
                        status.ToString().c_str());
                return nullptr;
            }
            return (struct value_t *)list;
        }
        case B_kv_rocks_count: {
            if (args.size() != 1) {
                yyerror("std._kv_rocks.count expects store");
                return nullptr;
            }
            std::shared_ptr<rocks_store> state;
            if (!rocks_store_from_value(args[0], state))
                return nullptr;
            std::lock_guard<std::mutex> lock(state->mutex);
            std::unique_ptr<rocksdb::Iterator> it(
                state->db->NewIterator(rocksdb::ReadOptions()));
            long long count = 0;
            for (it->SeekToFirst(); it->Valid(); it->Next())
                ++count;
            const rocksdb::Status status = it->status();
            if (!status.ok()) {
                yyerror("std._kv_rocks.count: %s",
                        status.ToString().c_str());
                return nullptr;
            }
            return newintval(count);
        }
        case B_kv_rocks_clear: {
            if (args.size() != 1) {
                yyerror("std._kv_rocks.clear expects store");
                return nullptr;
            }
            std::shared_ptr<rocks_store> state;
            if (!rocks_store_from_value(args[0], state))
                return nullptr;
            std::lock_guard<std::mutex> lock(state->mutex);
            std::unique_ptr<rocksdb::Iterator> it(
                state->db->NewIterator(rocksdb::ReadOptions()));
            rocksdb::WriteBatch batch;
            long long count = 0;
            for (it->SeekToFirst(); it->Valid(); it->Next()) {
                batch.Delete(it->key());
                ++count;
            }
            const rocksdb::Status iter_status = it->status();
            if (!iter_status.ok()) {
                yyerror("std._kv_rocks.clear: %s",
                        iter_status.ToString().c_str());
                return nullptr;
            }
            const rocksdb::Status status =
                state->db->Write(rocksdb::WriteOptions(), &batch);
            if (!status.ok()) {
                yyerror("std._kv_rocks.clear: %s",
                        status.ToString().c_str());
                return nullptr;
            }
            return newintval(count);
        }
        case B_kv_rocks_close: {
            if (args.size() != 1) {
                yyerror("std._kv_rocks.close expects store");
                return nullptr;
            }
            if (!args[0] || args[0]->type != T_userdata ||
                ((userdata_value_t *)args[0])->meta != &kRocksType) {
                yyerror("std._kv_rocks.close expects a store handle");
                return nullptr;
            }
            auto state = std::static_pointer_cast<rocks_store>(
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
            yyerror("unknown std._kv_rocks function");
            return nullptr;
    }
#else
    switch (functype) {
        case B_kv_rocks_available:
            if (!args.empty()) {
                yyerror("std._kv_rocks.available expects no arguments");
                return nullptr;
            }
            return newboolval(false);
        case B_kv_rocks_open:
            return rocks_unavailable("open");
        case B_kv_rocks_put:
            return rocks_unavailable("put");
        case B_kv_rocks_get:
            return rocks_unavailable("get");
        case B_kv_rocks_delete:
            return rocks_unavailable("delete");
        case B_kv_rocks_has:
            return rocks_unavailable("has");
        case B_kv_rocks_scan:
            return rocks_unavailable("scan");
        case B_kv_rocks_count:
            return rocks_unavailable("count");
        case B_kv_rocks_clear:
            return rocks_unavailable("clear");
        case B_kv_rocks_close:
            return rocks_unavailable("close");
        default:
            yyerror("unknown std._kv_rocks function");
            return nullptr;
    }
#endif
}
