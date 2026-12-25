/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include "AudioControl.h"

/* Each device has one fixed route. CoreAudio 27.3 HALS_IOA2Control::GetPropertyData
 * reads the current value and looks up its name in the selectors array; single-value
 * selectors explicitly advertise "multi-selector" = false when a boolean token is supplied. */
template <class Dictionary, class Number, class String, class Array, class Boolean, class SetNumber>
static void piano_audio_add_data_source(Array *controls, uint32_t id, bool input, Boolean *readOnly, SetNumber number,
                                        Boolean *multiSelector = nullptr)
{
    // IOAudioTypes.h: kIOAudioSelectorControlSelectionValueInternal{Microphone,Speaker}.
    const uint32_t source = input ? PIANO_AUDIO_DATASOURCE_INTERNAL_MIC : PIANO_AUDIO_DATASOURCE_INTERNAL_SPK;
    // AudioHardwareBase.h: kAudioSelectorControlProperty{CurrentItem,AvailableItems,ItemName}.
    const uint32_t properties[] = {0x73636369U, 0x73636169U, 0x7363696eU}; // 'scci', 'scai', 'scin'
    Dictionary *control = Dictionary::withCapacity(10);
    Dictionary *item = Dictionary::withCapacity(2);
    String *name = String::withCString(input ? "Internal Microphone" : "Internal Speakers");
    Array *items = Array::withCapacity(1);
    Array *selectors = Array::withCapacity(3);
    bool ok = control && item && name && items && selectors;
    for (uint32_t property : properties) {
        if (!ok) break;
        Number *n = Number::withNumber(property, 32);
        ok = n && selectors->setObject(n);
        if (n) n->release();
    }
    if (ok && multiSelector) ok = control->setObject("multi-selector", multiSelector);
    if (ok && number(control, "control ID", id) &&
        number(control, "base class", PIANO_AUDIO_CONTROL_BASE_SELECTOR) &&
        number(control, "class", PIANO_AUDIO_CONTROL_CLASS_DATASOURCE) &&
        number(control, "scope", piano_audio_control_scope(input)) &&
        number(control, "element", PIANO_AUDIO_CONTROL_ELEMENT_MAIN) &&
        control->setObject("read only", readOnly) && number(control, "value", source) &&
        control->setObject("property selectors", selectors) &&
        number(item, "value", source) && item->setObject("name", name) &&
        items->setObject(item) && control->setObject("selectors", items))
        controls->setObject(control);
    if (selectors) selectors->release();
    if (items) items->release();
    if (name) name->release();
    if (item) item->release();
    if (control) control->release();
}

/* Mirrors SiriFoundation SOAudioDevice (-audioSourceType:) + SOAudioSource (-suitabilityScore):
 * built-in ('bltn') input devices preserve their DataSource item ID ('imic' -> score 100 open,
 * 50 clamshell), whereas missing DataSource (0) or non-'bltn' virtual transport overwrites the
 * source type and yields score 0 (+1 default-input tie-breaker => Suitability 1 < 100). */
static inline uint32_t piano_audio_siri_suitability(uint32_t transportType, uint32_t dataSource,
                                                    bool clamshellClosed, bool isDefaultInput)
{
    const uint32_t effectiveType =
        (transportType == PIANO_AUDIO_TRANSPORT_BUILTIN || transportType == 0U) ? dataSource : transportType;
    uint32_t score = 0U;
    if (effectiveType == PIANO_AUDIO_DATASOURCE_INTERNAL_MIC) {
        score = clamshellClosed ? 50U : 100U;
    }
    if (isDefaultInput) ++score;
    return score;
}
