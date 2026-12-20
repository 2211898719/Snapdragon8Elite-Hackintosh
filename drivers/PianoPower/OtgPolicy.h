// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure OTG 5 V / 1250 mA budget & SC8541 charge-pump mutual exclusion policy for piano,
// modeled on erhai's ChargeModel.h OTG patterns. No I/O, no locks, no allocation.
#pragma once
#include <stdint.h>

namespace pianopower {

struct OtgPolicy {
    static constexpr uint32_t kDefaultOtgBoostMa = 1250u;
    static constexpr uint32_t kOtgNominalMv = 5000u;
    static constexpr uint8_t kForbiddenCpReverseReg = 0x05u;   // PIANO_CP_REG_REVERSE: never written

    struct Facts {
        bool policyOn = false;
        bool chargerUp = false;
        bool boardOtgReady = false;
        bool portAttached = false;
        bool portSourceSeen = false;   // external Rp seen: we are sink, never OTG source
        bool portSinkSeen = false;     // sink's Rd seen without external Rp
        bool ucsiFresh = false;
        bool ucsiConnected = false;
        bool ucsiSink = false;         // false => power provider
        bool mcaOtgBoostValid = false;
        int32_t mcaOtgBoost = 0;       // PIANO_MCA_OTG_BOOST (0x200d)
        bool mcaOtgGateValid = false;
        int32_t mcaOtgGate = 0;        // PIANO_MCA_OTG_GATE (0x200e)
        bool mcaOtgPluginValid = false;
        int32_t mcaOtgPlugin = 0;      // PIANO_MCA_OTG_PLUGIN (0x21020)
        bool mcaOnlineValid = false;
        int32_t mcaOnline = 0;         // bus voltage > 4 V (MCA attached/online)
        bool mcaDataRoleValid = false;
        int32_t mcaDataRole = 0;       // PIANO_MCA_DATA_ROLE (1 = UFP)
        bool mcaPdStateValid = false;
        int32_t mcaPdState = 0;        // PIANO_MCA_PD_STATE (2 = SNK_Ready)
        bool cpSwitching = false;
        bool cpSessionBusy = false;
    };

    struct Decision {
        uint32_t otgBoostMa = kDefaultOtgBoostMa;
        uint32_t otgBudgetMa = kDefaultOtgBoostMa;
        bool otgSourceReady = false;
        bool otgRequest = false;
        bool otgVbusActive = false;
        bool otgActive = false;
        bool allowCpSession = true;
        bool stopCpNow = false;
        bool sinkVetoed = false;
    };

    uint32_t otgBoostMa = kDefaultOtgBoostMa;
    Decision last{};

    explicit OtgPolicy(uint32_t boostMa = kDefaultOtgBoostMa)
        : otgBoostMa(boostMa > kDefaultOtgBoostMa ? kDefaultOtgBoostMa : boostMa)
    {
        last.otgBoostMa = otgBoostMa;
        last.otgBudgetMa = otgBoostMa;
    }

    void setBudgetMa(uint32_t boostMa)
    {
        otgBoostMa = boostMa > kDefaultOtgBoostMa ? kDefaultOtgBoostMa : boostMa;
    }

    static constexpr bool cpRegisterWriteAllowed(uint8_t reg)
    {
        return reg != kForbiddenCpReverseReg;
    }

    Decision evaluate(const Facts &f)
    {
        Decision d;
        d.otgBoostMa = otgBoostMa;
        d.otgBudgetMa = otgBoostMa;
        if (otgBoostMa == 0) {
            d.allowCpSession = true;
            last = d;
            return d;
        }
        const bool cpBlocking = f.cpSwitching || f.cpSessionBusy;
        const bool ucsiSinkActive = f.ucsiFresh && f.ucsiConnected && f.ucsiSink;
        const bool mcaSinkActive =
            (f.mcaOnlineValid && f.mcaOnline > 0 && !(f.mcaOtgBoostValid && f.mcaOtgBoost > 0)) ||
            (f.mcaDataRoleValid && f.mcaDataRole == 1) ||
            (f.mcaPdStateValid && (f.mcaPdState == 1 || f.mcaPdState == 2));
        const bool externalSource = f.portSourceSeen || ucsiSinkActive || mcaSinkActive;
        const bool ucsiProvider = f.ucsiFresh && f.ucsiConnected && !f.ucsiSink;
        const bool pmicSinkPartner = f.portAttached && f.portSinkSeen && !externalSource;
        const bool fwBoostOn = !externalSource && f.mcaOtgBoostValid && f.mcaOtgBoost > 0;
        const bool fwGateOn = !externalSource && f.mcaOtgGateValid && f.mcaOtgGate > 0;
        const bool fwPluginOn = !externalSource && f.mcaOtgPluginValid && f.mcaOtgPlugin > 0;

        d.otgRequest = !externalSource && (pmicSinkPartner || ucsiProvider || fwPluginOn || fwBoostOn);
        d.otgVbusActive = !externalSource && (fwBoostOn || ucsiProvider || (pmicSinkPartner && fwGateOn));
        d.sinkVetoed = externalSource;
        d.otgActive = d.otgRequest || d.otgVbusActive;
        d.otgSourceReady = f.policyOn && f.chargerUp && f.boardOtgReady && !cpBlocking && !externalSource;
        d.allowCpSession = !d.otgActive;
        d.stopCpNow = d.otgActive && cpBlocking;
        last = d;
        return d;
    }

    bool otgActive() const { return last.otgActive; }
    bool allowCpSession() const { return last.allowCpSession; }
};

}  // namespace pianopower
