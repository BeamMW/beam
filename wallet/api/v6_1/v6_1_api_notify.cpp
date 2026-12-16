// Copyright 2018 The Beam Team
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//    http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#include "utility/string_helpers.h"
#include "v6_1_api.h"

namespace beam::wallet
{
    namespace
    {
        void fillSystemState(json &parent, const HeightHash&stateID, IWalletDB::Ptr walletDB)
        {
            Block::SystemState::Full state, tip;
            walletDB->get_History().get_At(state, stateID.m_Height);
            walletDB->get_History().get_Tip(tip);

            Merkle::Hash stateHash, tipHash;
            state.get_Hash(stateHash);
            tip.get_Hash(tipHash);
            assert(stateID.m_Hash == stateHash);

            parent["current_height"] = stateID.m_Height;
            parent["current_state_hash"] = to_hex(stateHash.m_pData, stateHash.nBytes);
            parent["current_state_timestamp"] = state.m_TimeStamp;
            parent["prev_state_hash"] = to_hex(state.m_Prev.m_pData, state.m_Prev.nBytes);
            parent["is_in_sync"] = IsValidTimeStamp(state.m_TimeStamp);
            parent["tip_height"] = tip.get_Height();
            parent["tip_state_hash"] = to_hex(tipHash.m_pData, tipHash.nBytes);
            parent["tip_state_timestamp"] = tip.m_TimeStamp;
            parent["tip_prev_state_hash"] = to_hex(tip.m_Prev.m_pData, tip.m_Prev.nBytes);
        }
    }

    void V61Api::onSyncProgress(int done, int total)
    {
        if ((_evSubs & SubFlags::SyncProgress) == 0)
        {
            return;
        }

        // THIS METHOD IS NOT GUARDED
        try
        {
            auto walletDB = getWalletDB();

            HeightHash stateID = {};
            walletDB->getSystemStateID(stateID);

            json msg = json
            {
                {JsonRpcHeader, JsonRpcVersion},
                {"id", "ev_sync_progress"},
                {"result",
                    {
                        {"sync_requests_done", done},
                        {"sync_requests_total", total}
                    }
                }
            };

            fillSystemState(msg["result"], stateID, walletDB);
            _handler.sendAPIResponse(msg);
        }
        catch(std::exception& e)
        {
            BEAM_LOG_ERROR() << "V61Api::onSyncProgress failed: " << e.what();
        }
    }

    void V61Api::onOwnedNode(const PeerID& id, bool connected)
    {
        sendConnectionStatus();
    }

    void V61Api::onSystemStateChanged(const HeightHash& stateID)
    {
        if ((_evSubs & SubFlags::SystemState) == 0)
        {
            return;
        }

        // THIS METHOD IS NOT GUARDED
        try
        {
            json msg = json
            {
                {JsonRpcHeader, JsonRpcVersion},
                {"id", "ev_system_state"},
                {"result", {}}
            };

            fillSystemState(msg["result"], stateID, getWalletDB());
            _handler.sendAPIResponse(msg);
        }
        catch(std::exception& e)
        {
            BEAM_LOG_ERROR() << "V61Api::onSystemStateChanged failed: " << e.what();
        }
    }

    void V61Api::fillAssetInfo(json& res, const WalletAsset& info)
    {
        // V6 behavior
        V6Api::fillAssetInfo(res, info);

        // V6.1 additions
        WalletAssetMeta meta(info);
        auto pairs = meta.GetMetaMap();

        res["metadata_kv"]      = !pairs.empty();
        res["metadata_std_min"] = meta.isStd_v5_0();
        res["metadata_v50"]     = meta.isStd_v5_0();
        res["metadata_v60"]     = meta.isStd_v6_0();
        res["metadata_std"]     = meta.isStd();

        if (!pairs.empty())
        {
            res["metadata_pairs"] = json::object();
            for (auto& pair: pairs)
            {
                res["metadata_pairs"][string_helpers::replaceInvalidUtf8(std::string(pair.first))] = string_helpers::replaceInvalidUtf8(std::move(pair.second));
            }
        }
    }

    void V61Api::onAssetsChanged(ChangeAction action, const std::vector<Asset::ID>& ids)
    {
        try
        {
            json msg = json
            {
                {JsonRpcHeader, JsonRpcVersion},
                {"id", "ev_assets_changed"},
                {"result",
                    {
                        {"change", action},
                        {"change_str", std::to_string(action)},
                        {"assets", json::array()}
                    }
                }
            };

            auto& arr = msg["result"]["assets"];
            if (action == ChangeAction::Removed)
            {
                for (auto aid: ids)
                {
                    arr.push_back({
                        {"asset_id", aid}
                    });
                }
            }
            else
            {
                for (auto aid: ids)
                {
                    if (const auto oasset = getWalletDB()->findAsset(aid))
                    {
                        auto obj = json::object();
                        fillAssetInfo(obj, *oasset);
                        arr.push_back(obj);
                    }
                    else
                    {
                        BEAM_LOG_WARNING() << "onAssetsChanged: failed to find asset " << aid << ", action" << std::to_string(action);
                    }
                }
            }

            // allow reset even if empty
            // do not notify for other actions if empty
            if (action == ChangeAction::Reset || !arr.empty())
            {
                _handler.sendAPIResponse(msg);
            }
        }
        catch(std::exception& e)
        {
            BEAM_LOG_ERROR() << "V61Api::onAssetsChanged failed: " << e.what();
        }
    }

    void V61Api::onAssetChanged(ChangeAction action, beam::Asset::ID assetId)
    {
        if ((_evSubs & SubFlags::AssetChanged) == 0)
        {
            return;
        }

        try
        {
            std::vector<Asset::ID> ids;
            ids.push_back(assetId);
            onAssetsChanged(action, ids);
        }
        catch(std::exception& e)
        {
            BEAM_LOG_ERROR() << "V61Api::onAssetChanged failed: " << e.what();
        }
    }

    template<>
    void V61Api::onCoinsChangedImp(ChangeAction action, const std::vector<ApiCoin>& coins)
    {
        json msg = json
        {
            {JsonRpcHeader, JsonRpcVersion},
            {"id", "ev_utxos_changed"},
            {"result",
                {
                    {"change", action},
                    {"change_str", std::to_string(action)},
                    {"utxos", json::array()}
                }
            }
        };

        // allow reset even if empty
        // do not notify for other actions if empty
        if (action == ChangeAction::Reset || !coins.empty())
        {
            fillCoins(msg["result"]["utxos"], coins);
            _handler.sendAPIResponse(msg);
        }
    }

    template<typename T>
    void V61Api::onCoinsChangedImp(ChangeAction action, const std::vector<T>& changed)
    {
        static_assert(std::is_same<Coin, T>::value || std::is_same<ShieldedCoin, T>::value);
        try
        {
            if ((_evSubs & SubFlags::CoinsChanged) == 0)
            {
                return;
            }

            const auto caEnabled = getCAEnabled();
            std::vector<ApiCoin> coins;

            for (const auto &c: changed)
            {
                if (c.isAsset() && !caEnabled)
                {
                    continue;
                }

                ApiCoin::EmplaceCoin(coins, c);
            }

            onCoinsChangedImp(action, coins);
        }
        catch(std::exception& e)
        {
            BEAM_LOG_ERROR() << "V61Api::onCoinsChangedImp failed: " << e.what();
        }
    }

    void V61Api::onCoinsChanged(ChangeAction action, const std::vector<Coin>& changed)
    {
        onCoinsChangedImp<Coin>(action, changed);
    }

    void V61Api::onShieldedCoinsChanged(ChangeAction action, const std::vector<ShieldedCoin>& changed)
    {
        onCoinsChangedImp<ShieldedCoin>(action, changed);
    }

    void V61Api::onAddressChanged(ChangeAction action, const std::vector<WalletAddress>& items)
    {
        if ((_evSubs & SubFlags::AddrsChanged) == 0)
        {
            return;
        }

        try
        {
            json msg = json
            {
                {JsonRpcHeader, JsonRpcVersion},
                {"id", "ev_addrs_changed"},
                {"result",
                    {
                        {"change", action},
                        {"change_str", std::to_string(action)},
                        {"addrs", json::array()}
                    }
                }
            };

            auto notify = [&](const std::vector<WalletAddress>& list) {
                // allow reset even if empty
                // do not notify for other actions if empty
                if (action == ChangeAction::Reset || !list.empty())
                {
                    fillAddresses(msg["result"]["addrs"], list);
                    _handler.sendAPIResponse(msg);
                }
            };

            const auto& appid = getAppId();
            if (appid.empty())
            {
                return notify(items);
            }

            std::vector<WalletAddress> filtered;
            std::copy_if(
                items.begin(),
                items.end(),
                std::back_inserter(filtered),
                [appid](const auto& addr) -> bool
                {
                    return addr.m_category == appid;
                }
            );
            notify(filtered);
        }
        catch(std::exception& e)
        {
            BEAM_LOG_ERROR() << "V61Api::onAddressChanged failed: " << e.what();
        }
    }

    void V61Api::onTransactionChanged(ChangeAction action, const std::vector<TxDescription>& changed)
    {
        if ((_evSubs & SubFlags::TXsChanged) == 0)
        {
            return;
        }

        try
        {
            json msg = json
            {
                {JsonRpcHeader, JsonRpcVersion},
                {"id", "ev_txs_changed"},
                {"result",
                    {
                        {"change", action},
                        {"change_str", std::to_string(action)},
                        {"txs", json::array()}
                    }
                }
            };

            auto walletDB = getWalletDB();
            HeightHash stateID = {};
            walletDB->getSystemStateID(stateID);

            std::vector<Status::Response> items;
            for(const auto& tx: changed)
            {
                if (!allowedTx(tx))
                {
                    continue;
                }

                Status::Response &item = items.emplace_back();
                item.tx = tx;
                item.txProofHeight = storage::DeduceTxProofHeight(*walletDB, tx);
                item.systemHeight = stateID.m_Height;
                item.withRates = true;
            }

            // allow reset even if empty
            // do not notify for other actions if empty
            if (action == ChangeAction::Reset || !items.empty())
            {
                fillTransactions(msg["result"]["txs"], items);
                _handler.sendAPIResponse(msg);
            }
        }
        catch(std::exception& e)
        {
            BEAM_LOG_ERROR() << "V61Api::onTransactionChanged failed: " << e.what();
        }
    }

#ifdef BEAM_ATOMIC_SWAP_SUPPORT
    void V61Api::onSwapOffersChanged(ChangeAction action, const std::vector<SwapOffer>& offers)
    {
        if ((_evSubs & SubFlags::SwapOffersChanged) == 0)
        {
            return;
        }

        if (action != ChangeAction::Reset && offers.empty())
        {
            return;
        }

        try
        {
            auto walletDB = getWalletDB();
            json board;
            V6Api::getResponse("ev_swap_offers_changed", OffersBoard::Response{walletDB->getAddresses(true), walletDB->getCurrentHeight(), offers}, board);

            json msg = json
            {
                {JsonRpcHeader, JsonRpcVersion},
                {"id", "ev_swap_offers_changed"},
                {"result",
                    {
                        {"change", action},
                        {"change_str", std::to_string(action)},
                        {"offers", board["result"]}
                    }
                }
            };

            _handler.sendAPIResponse(msg);
        }
        catch(std::exception& e)
        {
            BEAM_LOG_ERROR() << "V61Api::onSwapOffersChanged failed: " << e.what();
        }
    }
#endif  // BEAM_ATOMIC_SWAP_SUPPORT

#ifdef BEAM_ASSET_SWAP_SUPPORT
    void V61Api::fillDexOrders(json& arr, const std::vector<DexOrder>& orders)
    {
        for (const auto& order: orders)
        {
            arr.push_back(json
            {
                {"id", order.getID().to_string()},
                {"sendAmount", order.getSendAmount()},
                {"sendCurrencyName", order.getSendAssetSName()},
                {"sendAssetId", order.getSendAssetId()},
                {"receiveAmount", order.getReceiveAmount()},
                {"receiveCurrencyName", order.getReceiveAssetSName()},
                {"receiveAssetId", order.getReceiveAssetId()},
                {"create_time", order.getCreation()},
                {"expire_time", order.getExpiration()},
                {"isMy", order.isMine()}
            });
        }
    }

    void V61Api::onDexOrdersChanged(ChangeAction action, const std::vector<DexOrder>& orders)
    {
        if ((_evSubs & SubFlags::AssetsSwapOffersChanged) == 0)
        {
            return;
        }

        if (action != ChangeAction::Reset && orders.empty())
        {
            return;
        }

        try
        {
            json msg = json
            {
                {JsonRpcHeader, JsonRpcVersion},
                {"id", "ev_assets_swap_offers_changed"},
                {"result",
                    {
                        {"change", action},
                        {"change_str", std::to_string(action)},
                        {"offers", json::array()}
                    }
                }
            };

            fillDexOrders(msg["result"]["offers"], orders);
            _handler.sendAPIResponse(msg);
        }
        catch(std::exception& e)
        {
            BEAM_LOG_ERROR() << "V61Api::onDexOrdersChanged failed: " << e.what();
        }
    }
#endif  // BEAM_ASSET_SWAP_SUPPORT

    void V61Api::onNodeConnectionFailed(const proto::NodeConnection::DisconnectReason& dr)
    {
        sendConnectionStatus();
    }

    void V61Api::onNodeConnectedStatusChanged(bool isNodeConnected)
    {
        sendConnectionStatus();
    }

    void V61Api::sendConnectionStatus()
    {
        if ((_evSubs & SubFlags::ConnectChanged) == 0)
        {
            return;
        }
        // THIS METHOD IS NOT GUARDED
        try
        {
            _handler.sendAPIResponse(fillConnectionState());
        }
        catch (std::exception& e)
        {
            BEAM_LOG_ERROR() << "V61Api::sendConnectionStatus failed: " << e.what();
        }
    }

    json V61Api::fillConnectionState() const
    {
        if (!_network)
        {
            assert(false);
            throw std::runtime_error("fillConnectionState is called while empty _network");
        }

        json msg = json
        {
            {JsonRpcHeader, JsonRpcVersion},
            {"id", "ev_connection_changed"},
            {"result", {}}
        };

        auto& parent = msg["result"];
        parent["node_connected"] = (_network->getConnections() > 0);
        parent["own_node"] = getWallet()->IsConnectedToOwnNode();

        const auto& error = _network->getLastError();
        if (!error.empty())
        { 
            parent["last_connect_error"] = error;
        }

        return msg;
    }
}
