/////////////////////////////////////////////////////////////////////////////
// Name:        calcalignmentxposfunctor.cpp
// Author:      David Bauer
// Created:     2023
// Copyright (c) Authors and others. All rights reserved.
/////////////////////////////////////////////////////////////////////////////

#include "calcalignmentxposfunctor.h"

//----------------------------------------------------------------------------

#include "accid.h"
#include "doc.h"
#include "jsonxx.h"
#include "durationinterface.h"
#include "keysig.h"
#include "layerelement.h"
#include "measure.h"
#include "system.h"

#include <algorithm>
#include <cmath>
#include <tuple>

//----------------------------------------------------------------------------

namespace vrv {

//----------------------------------------------------------------------------
// CalcAlignmentXPosFunctor
//----------------------------------------------------------------------------

CalcAlignmentXPosFunctor::CalcAlignmentXPosFunctor(Doc *doc) : DocFunctor(doc)
{
    m_previousTime = 0;
    m_previousXRel = 0;
    m_longestActualDur = DURATION_NONE;
    m_estimatedJustificationRatio = 1.0;
    m_lastNonTimestamp = NULL;
    m_measureAligner = NULL;
    m_ruleScale = 0.0;

    const std::string anchors = doc->GetOptions()->m_spacingRuleAnchors.GetValue();
    if (doc->GetOptions()->m_spacingRule.GetValue() && !anchors.empty()) {
        jsonxx::Object json;
        if (!json.parse(anchors)) {
            LogWarning("spacingRuleAnchors: cannot parse the JSON, no anchors");
        }
        else {
            for (const auto &[name, into] : { std::make_pair(std::string("notes"), &m_noteAnchors),
                     std::make_pair(std::string("bars"), &m_barAnchors) }) {
                if (!json.has<jsonxx::Object>(name)) continue;
                for (const auto &[id, value] : json.get<jsonxx::Object>(name).kv_map()) {
                    if (value->is<jsonxx::Number>()) (*into)[id] = value->get<jsonxx::Number>();
                }
            }
        }
    }
    const std::string steps = doc->GetOptions()->m_spacingRuleSteps.GetValue();
    if (doc->GetOptions()->m_spacingRule.GetValue() && !steps.empty()) {
        jsonxx::Object json;
        if (!json.parse(steps)) {
            LogWarning("spacingRuleSteps: cannot parse the JSON, no steps given");
        }
        else {
            for (const auto &[name, into] : { std::make_pair(std::string("notes"), &m_stepNotes),
                     std::make_pair(std::string("bars"), &m_stepBars),
                     std::make_pair(std::string("starts"), &m_stepStarts) }) {
                if (!json.has<jsonxx::Object>(name)) continue;
                for (const auto &[id, value] : json.get<jsonxx::Object>(name).kv_map()) {
                    if (value->is<jsonxx::Number>()) (*into)[id] = value->get<jsonxx::Number>();
                }
            }
        }
    }
    const Options *options = doc->GetOptions();
    if (options->m_spacingRule.GetValue()
        && ((options->m_spacingRuleJitterMeasure.GetValue() > 0.0) || (options->m_spacingRuleJitterStep.GetValue() > 0.0)
            || (options->m_spacingRuleJitterStart.GetValue() > 0.0)
            || (options->m_spacingRuleJitterHead.GetValue() > 0.0)
            || (options->m_spacingRuleJitterHeadSystem.GetValue() > 0.0))) {
        int index = 0;
        for (Object *object : doc->FindAllDescendantsByType(MEASURE)) {
            m_measureIndex[vrv_cast<const Measure *>(object)] = index++;
        }
        index = 0;
        for (Object *object : doc->FindAllDescendantsByType(SYSTEM)) {
            m_systemIndex[object] = index++;
        }
    }
}

FunctorCode CalcAlignmentXPosFunctor::VisitAlignment(Alignment *alignment)
{
    // Do not set an x pos for anything before the barline (including it)
    if (alignment->GetType() <= ALIGNMENT_MEASURE_LEFT_BARLINE) return FUNCTOR_CONTINUE;

    int intervalXRel = 0;
    Fraction intervalTime = alignment->GetTime() - m_previousTime;

    if (alignment->GetType() > ALIGNMENT_MEASURE_RIGHT_BARLINE) {
        intervalTime = 0;
    }

    // Do not move aligners that are only time-stamps at this stage but add it to the pending list
    if (alignment->HasTimestampOnly()) {
        m_timestamps.push_back(alignment);
        return FUNCTOR_CONTINUE;
    }

    if (intervalTime > 0) {
        intervalXRel = Alignment::HorizontalSpaceForDuration(intervalTime, m_longestActualDur,
            m_doc->GetOptions()->m_spacingLinear.GetValue(), m_doc->GetOptions()->m_spacingNonLinear.GetValue());
        // LogDebug("CalcAlignmentXPos: intervalTime=%.2f intervalXRel=%d", intervalTime, intervalXRel);
    }

    const MapOfIntGraceAligners &graceAligners = alignment->GetGraceAligners();
    for (const auto &[key, value] : graceAligners) {
        value->SetGraceAlignmentXPos(m_doc);
    }

    alignment->SetXRel(m_previousXRel + intervalXRel * DEFINITION_FACTOR * m_estimatedJustificationRatio);
    m_previousTime = alignment->GetTime();
    m_previousXRel = alignment->GetXRel();

    // This is an alignment which is not timestamp only. If we have a list of pending timestamp
    // alignments, then we now need to move them appropriately
    if (!m_timestamps.empty() && m_lastNonTimestamp) {
        int startXRel = m_lastNonTimestamp->GetXRel();
        Fraction startTime = m_lastNonTimestamp->GetTime();
        Fraction endTime = alignment->GetTime();
        // We have timestamp alignments between the left barline and the first beat. We need
        // to use the MeasureAligner::m_initialTstampDur to calculate the time (percentage) position
        if (m_lastNonTimestamp->GetType() == ALIGNMENT_MEASURE_LEFT_BARLINE) {
            startTime = m_measureAligner->GetInitialTstampDur();
        }
        // The duration since the last alignment and the current one
        Fraction duration = endTime - startTime;
        int space = alignment->GetXRel() - m_lastNonTimestamp->GetXRel();
        // For each timestamp alignment, move them proportionally to the space we currently have
        for (auto &tsAlignment : m_timestamps) {
            // Avoid division by zero (nothing to move with the alignment anyway
            if (duration == 0) break;
            double percent = ((tsAlignment->GetTime() - startTime) / duration).ToDouble();
            tsAlignment->SetXRel(startXRel + space * percent);
        }
        m_timestamps.clear();
    }

    // Do not use clef change and gracenote alignment as reference since these are not aligned at this stage
    if (!alignment->IsOfType({ ALIGNMENT_CLEF, ALIGNMENT_GRACENOTE })) m_lastNonTimestamp = alignment;

    return FUNCTOR_CONTINUE;
}

FunctorCode CalcAlignmentXPosFunctor::VisitMeasure(Measure *measure)
{
    if (m_doc->GetOptions()->m_spacingRule.GetValue() && measure->IsMeasuredMusic()) {
        this->RuleSpace(measure, true);
        for (Object *child : measure->m_measureAligner.GetChildren()) {
            Alignment *alignment = vrv_cast<Alignment *>(child);
            for (const auto &[key, value] : alignment->GetGraceAligners()) {
                value->SetGraceAlignmentXPos(m_doc);
            }
        }
        return FUNCTOR_SIBLINGS;
    }

    // We start a new Measure
    // Reset the previous time position and x_rel to 0;
    m_previousTime = 0;
    // We un-measured music we never have a left barline, so do not add a default space
    m_previousXRel = (measure->IsMeasuredMusic()) ? m_doc->GetDrawingUnit(100) : 0;

    measure->m_measureAligner.Process(*this);

    return FUNCTOR_SIBLINGS;
}

FunctorCode CalcAlignmentXPosFunctor::VisitMeasureAligner(MeasureAligner *measureAligner)
{

    m_lastNonTimestamp = measureAligner->GetLeftBarLineAlignment();
    m_measureAligner = measureAligner;

    return FUNCTOR_CONTINUE;
}

FunctorCode CalcAlignmentXPosFunctor::VisitSystem(System *system)
{
    if (m_doc->GetOptions()->m_spacingRule.GetValue()) {
        const double ss = 2.0 * m_doc->GetDrawingUnit(100);
        m_ruleScale = m_doc->GetOptions()->m_spacingRuleQuarter.GetValue() * ss;
        // Once the systems are known, take the room of a quarter note that fills this one
        if (m_doc->IsCastOff()) {
            ListOfObjects measures = system->FindAllDescendantsByType(MEASURE, false);
            RuleSums sums;
            Measure *first = NULL;
            for (Object *object : measures) {
                Measure *measure = vrv_cast<Measure *>(object);
                if (!measure->IsMeasuredMusic()) continue;
                if (!first) first = measure;
                const RuleSums one = this->RuleSpace(measure, false);
                sums.flex += one.flex;
                sums.fixed += one.fixed;
            }
            if (first && (sums.flex > 0.0)) {
                const double available
                    = (m_doc->m_drawingPageContentWidth - system->m_systemLeftMar - system->m_systemRightMar) / ss;
                const double room
                    = (available - this->RuleStart(first) - this->RuleStartShift(first) - sums.fixed) / sums.flex;
                if (room > 0.0) m_ruleScale = room * ss;
            }
        }
        return FUNCTOR_CONTINUE;
    }

    const double ratio = system->EstimateJustificationRatio(m_doc);
    if ((!system->IsLastOfMdiv() && !system->IsLastOfSelection()) || (ratio < m_estimatedJustificationRatio)) {
        m_estimatedJustificationRatio = ratio;
    }

    return FUNCTOR_CONTINUE;
}

//----------------------------------------------------------------------------
// Ruled spacing (fakeverovio)
//----------------------------------------------------------------------------

namespace {

    // The play is drawn from a hash of (seed, what it is for, index): the same in every pass and on every machine
    uint64_t RuleMix(uint64_t x)
    {
        x += 0x9e3779b97f4a7c15ULL;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        return x ^ (x >> 31);
    }

    double RuleUniform(int seed, uint64_t what, uint64_t index)
    {
        const uint64_t h = RuleMix(RuleMix(RuleMix((uint64_t)seed) ^ what) ^ (index + 1));
        return ((double)(h >> 11) + 0.5) / 9007199254740992.0; // in (0, 1)
    }

    double RuleNormal(int seed, uint64_t what, uint64_t index)
    {
        const double u1 = RuleUniform(seed, what, 2 * index);
        const double u2 = RuleUniform(seed, what, 2 * index + 1);
        return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
    }

    double RuleStudent(int seed, uint64_t what, uint64_t index, int dof)
    {
        const uint64_t base = index * (uint64_t)(dof + 1);
        const double z = RuleNormal(seed, what, base);
        if (dof <= 0) return z;
        double chi = 0.0;
        for (int j = 1; j <= dof; ++j) {
            const double y = RuleNormal(seed, what, base + j);
            chi += y * y;
        }
        return z / sqrt(chi / dof);
    }

} // namespace

double CalcAlignmentXPosFunctor::RuleStep(Measure *measure, int step, const std::vector<std::string> &ids, bool bar) const
{
    if (bar) {
        const auto given = m_stepBars.find(measure->GetID());
        if (given != m_stepBars.end()) return given->second;
    }
    else {
        for (const std::string &id : ids) {
            const auto given = m_stepNotes.find(id);
            if (given != m_stepNotes.end()) return given->second;
        }
    }
    const Options *options = m_doc->GetOptions();
    const double perMeasure = options->m_spacingRuleJitterMeasure.GetValue();
    const double perStep = options->m_spacingRuleJitterStep.GetValue();
    if ((perMeasure <= 0.0) && (perStep <= 0.0)) return 0.0;
    const auto at = m_measureIndex.find(measure);
    const uint64_t index = (at != m_measureIndex.end()) ? (uint64_t)at->second : 0;
    const int seed = options->m_spacingRuleSeed.GetValue();
    const int dof = options->m_spacingRuleJitterDof.GetValue();
    double e = 0.0;
    if (perMeasure > 0.0) e += perMeasure * RuleStudent(seed, 1, index, dof);
    if (perStep > 0.0) e += perStep * RuleStudent(seed, 2 + (index << 16), (uint64_t)step, dof);
    return e;
}

double CalcAlignmentXPosFunctor::RuleHeadShift(Measure *measure, const std::vector<std::string> &ids) const
{
    for (const std::string &id : ids) {
        const auto given = m_stepNotes.find(id);
        if (given != m_stepNotes.end()) return given->second;
    }
    const Options *options = m_doc->GetOptions();
    const double scale = options->m_spacingRuleJitterHead.GetValue();
    const double perSystem = options->m_spacingRuleJitterHeadSystem.GetValue();
    if ((scale <= 0.0) && (perSystem <= 0.0)) return 0.0;
    const int seed = options->m_spacingRuleSeed.GetValue();
    const int dof = options->m_spacingRuleJitterDof.GetValue();
    double e = 0.0;
    if (scale > 0.0) {
        const auto at = m_measureIndex.find(measure);
        const uint64_t index = (at != m_measureIndex.end()) ? (uint64_t)at->second : 0;
        e += scale * RuleStudent(seed, 4, index, dof);
    }
    if (perSystem > 0.0) {
        // one draw for every head step of the measure's system
        const Object *system = measure->GetFirstAncestor(SYSTEM);
        const auto at = m_systemIndex.find(system);
        const uint64_t index = (at != m_systemIndex.end()) ? (uint64_t)at->second : 0;
        e += perSystem * RuleStudent(seed, 5, index, dof);
    }
    return e;
}

double CalcAlignmentXPosFunctor::RuleStartShift(Measure *measure) const
{
    const auto given = m_stepStarts.find(measure->GetID());
    if (given != m_stepStarts.end()) return given->second;
    const Options *options = m_doc->GetOptions();
    const double scale = options->m_spacingRuleJitterStart.GetValue();
    if (scale <= 0.0) return 0.0;
    const auto at = m_measureIndex.find(measure);
    const uint64_t index = (at != m_measureIndex.end()) ? (uint64_t)at->second : 0;
    return scale * RuleStudent(options->m_spacingRuleSeed.GetValue(), 3, index, options->m_spacingRuleJitterDof.GetValue());
}

double CalcAlignmentXPosFunctor::RuleStart(Measure *measure) const
{
    const Options *options = m_doc->GetOptions();
    int keys = 0;
    bool meter = false;
    for (Object *child : measure->m_measureAligner.GetChildren()) {
        Alignment *alignment = vrv_cast<Alignment *>(child);
        if (!alignment->IsOfType({ ALIGNMENT_SCOREDEF_KEYSIG, ALIGNMENT_SCOREDEF_METERSIG })) continue;
        for (Object *reference : alignment->GetChildren()) {
            for (Object *object : reference->GetChildren()) {
                if (object->Is(KEYSIG)) {
                    keys = std::max(keys, vrv_cast<KeySig *>(object)->GetAccidCount());
                }
                else if (object->Is({ METERSIG, METERSIGGRP })) {
                    meter = true;
                }
            }
        }
    }
    return options->m_spacingRuleStart.GetValue() + options->m_spacingRulePerKey.GetValue() * keys
        + options->m_spacingRuleMeter.GetValue() * (meter ? 1.0 : 0.0);
}

CalcAlignmentXPosFunctor::RuleSums CalcAlignmentXPosFunctor::RuleSpace(Measure *measure, bool apply)
{
    const Options *options = m_doc->GetOptions();
    const double alpha = options->m_spacingRuleAlpha.GetValue();
    const double restFactor = options->m_spacingRuleRest.GetValue();
    const double tail = options->m_spacingRuleTail.GetValue();
    const double accidRoom = options->m_spacingRuleAccid.GetValue();
    const double dotRoom = options->m_spacingRuleDot.GetValue();
    const double graceRoom = options->m_spacingRuleGrace.GetValue();
    const double head = options->m_spacingRuleHead.GetValue();
    const bool sounding = options->m_spacingRuleSounding.GetValue();
    const double ss = 2.0 * m_doc->GetDrawingUnit(100);
    // (Measure::IsFirstInSystem takes the first measure of a section or an ending for the system's)
    const Object *system = measure->GetFirstAncestor(SYSTEM);
    const bool firstInSystem = system && (system->FindDescendantByType(MEASURE) == measure);

    MeasureAligner &aligner = measure->m_measureAligner;
    // Times in quarter notes (alignment times are in whole notes)
    const double barTime = aligner.GetRightBarLineAlignment()->GetTime().ToDouble() * 4.0;

    // The columns: alignments with notes, chords or rests that take time
    struct Column {
        Alignment *alignment = NULL;
        double time = 0.0;
        bool accid = false;
        bool dot = false;
        int graces = 0;
        double anchor = std::nan(""); // staff spaces from the system's start (spacingRuleAnchors)
        std::vector<std::string> ids; // of its notes, chords and rests (spacingRuleSteps)
        std::vector<std::tuple<double, double, bool>> events; // (end, duration, rest)
    };
    std::vector<Column> columns;
    int graces = 0;
    for (Object *child : aligner.GetChildren()) {
        Alignment *alignment = vrv_cast<Alignment *>(child);
        const AlignmentType type = alignment->GetType();
        if ((type <= ALIGNMENT_MEASURE_LEFT_BARLINE) || (type >= ALIGNMENT_MEASURE_RIGHT_BARLINE)) continue;
        if (type == ALIGNMENT_GRACENOTE) {
            for (const auto &[key, graceAligner] : alignment->GetGraceAligners()) {
                graces = std::max(graces, (int)graceAligner->GetChildCount(ALIGNMENT));
            }
            continue;
        }
        if (!alignment->IsOfType({ ALIGNMENT_DEFAULT, ALIGNMENT_FULLMEASURE, ALIGNMENT_FULLMEASURE2 })) continue;
        Column column;
        column.alignment = alignment;
        column.time = alignment->GetTime().ToDouble() * 4.0;
        for (Object *reference : alignment->GetChildren()) {
            for (Object *object : reference->GetChildren()) {
                LayerElement *element = dynamic_cast<LayerElement *>(object);
                if (!element || element->IsGraceNote()) continue;
                if (element->Is({ NOTE, CHORD, REST, MREST, MULTIREST })) column.ids.push_back(element->GetID());
                if (!m_noteAnchors.empty() && element->Is({ NOTE, CHORD, REST, MREST, MULTIREST })) {
                    const auto anchor = m_noteAnchors.find(element->GetID());
                    if (anchor != m_noteAnchors.end()) {
                        column.anchor = std::isnan(column.anchor) ? anchor->second : std::min(column.anchor, anchor->second);
                    }
                }
                if (element->Is(ACCID)) {
                    Accid *accid = vrv_cast<Accid *>(element);
                    if (accid->HasAccid()) column.accid = true;
                    continue;
                }
                const bool rest = element->Is({ REST, MREST, MULTIREST });
                if (!rest && !element->Is({ NOTE, CHORD })) continue;
                if (element->Is(NOTE) && element->GetFirstAncestor(CHORD, MAX_CHORD_DEPTH)) continue;
                const double duration = element->Is({ MREST, MULTIREST })
                    ? (barTime - column.time)
                    : element->GetAlignmentDuration().ToDouble() * 4.0;
                if (duration <= 0.0) continue;
                column.events.push_back({ column.time + duration, duration, rest });
                const DurationInterface *interface = element->GetDurationInterface();
                if (interface && (interface->GetDots() > 0)) column.dot = true;
            }
        }
        if (column.events.empty()) continue;
        column.graces = graces;
        graces = 0;
        columns.push_back(column);
    }

    RuleSums sums;
    if (columns.empty()) {
        // Nothing that takes time: the measure gets the room of its length
        sums.flex = (barTime > 0.0) ? pow(barTime, alpha) * tail : 0.0;
        sums.fixed = firstInSystem ? 0.0 : head;
        if (apply) {
            for (Object *child : aligner.GetChildren()) {
                Alignment *alignment = vrv_cast<Alignment *>(child);
                if (alignment->GetType() <= ALIGNMENT_MEASURE_LEFT_BARLINE) continue;
                const bool after = (alignment->GetType() >= ALIGNMENT_MEASURE_RIGHT_BARLINE);
                alignment->SetXRel(after ? (int)round(sums.flex * m_ruleScale) : 0);
                alignment->SetRuleFlex(after ? sums.flex * m_ruleScale : 0.0);
            }
        }
        return sums;
    }

    // Walk the columns: duration rooms (flex) and fixed rooms (staff spaces) up to each column and the barline
    const int n = (int)columns.size();
    std::vector<double> flexAt(n, 0.0), fixedAt(n, 0.0);
    double flex = 0.0;
    // the step from the barline: its play is staff spaces added (a rule may give it no room to multiply)
    double fixed = firstInSystem ? 0.0
                                 : std::max(0.0,
                                     head + accidRoom * columns[0].accid + graceRoom * columns[0].graces
                                         + this->RuleHeadShift(measure, columns[0].ids));
    fixedAt[0] = fixed;
    double barFlex = 0.0, barFixed = 0.0;
    std::vector<std::tuple<double, double, bool>> heard;
    for (int i = 0; i < n; ++i) {
        const Column &column = columns.at(i);
        heard.erase(std::remove_if(heard.begin(), heard.end(),
                        [&column](const auto &event) { return std::get<0>(event) <= column.time + 1e-6; }),
            heard.end());
        heard.insert(heard.end(), column.events.begin(), column.events.end());
        const bool last = (i + 1 == n);
        double end = column.time;
        if (!last) {
            end = columns.at(i + 1).time;
        }
        else {
            for (const auto &event : heard) end = std::max(end, std::get<0>(event));
        }
        const double dt = std::max(end - column.time, 0.0);
        double room = 0.0;
        bool rest = false;
        if (!sounding || heard.empty()) {
            room = (dt > 0.0) ? pow(dt, alpha) : 0.0;
            rest = !heard.empty()
                && std::all_of(heard.begin(), heard.end(), [](const auto &event) { return std::get<2>(event); });
        }
        else {
            const auto shortest = std::min_element(heard.begin(), heard.end(), [](const auto &a, const auto &b) {
                return std::make_pair(std::get<1>(a), std::get<2>(a)) < std::make_pair(std::get<1>(b), std::get<2>(b));
            });
            const double d = std::get<1>(*shortest);
            rest = std::get<2>(*shortest);
            room = ((dt > 0.0) && (d > 0.0)) ? pow(d, alpha) * dt / d : 0.0;
        }
        if (rest) room *= restFactor;
        if (last) room *= tail;
        double stepFixed = dotRoom * column.dot;
        if (!last) stepFixed += accidRoom * columns.at(i + 1).accid + graceRoom * columns.at(i + 1).graces;
        static const std::vector<std::string> none;
        const double play = exp(this->RuleStep(measure, i + 1, last ? none : columns.at(i + 1).ids, last));
        flex += room * play;
        fixed += stepFixed * play;
        if (!last) {
            flexAt[i + 1] = flex;
            fixedAt[i + 1] = fixed;
        }
        else {
            barFlex = flex;
            barFixed = fixed;
        }
    }
    sums.flex = barFlex;
    sums.fixed = barFixed;
    // A measure with anchors stands where they put it: nothing of it to stretch
    const auto barAnchor = m_barAnchors.find(measure->GetID());
    const bool anchored = (barAnchor != m_barAnchors.end())
        || std::any_of(columns.begin(), columns.end(), [](const Column &c) { return !std::isnan(c.anchor); });
    if (anchored) {
        sums.flex = 0.0;
        sums.fixed = 0.0;
    }
    if (!apply) return sums;

    // Every alignment from the left barline to the right one stands where its time puts it
    auto xOf = [&](double flexRoom, double fixedRoom) {
        return (int)round(flexRoom * m_ruleScale + (fixedRoom - fixedAt[0]) * ss);
    };
    for (Object *child : aligner.GetChildren()) {
        Alignment *alignment = vrv_cast<Alignment *>(child);
        const AlignmentType type = alignment->GetType();
        if (type <= ALIGNMENT_MEASURE_LEFT_BARLINE) continue;
        if (type >= ALIGNMENT_MEASURE_RIGHT_BARLINE) {
            alignment->SetXRel(xOf(barFlex, barFixed));
            alignment->SetRuleFlex(barFlex * m_ruleScale);
            continue;
        }
        const double time = alignment->GetTime().ToDouble() * 4.0;
        // the first column at or after this time
        int j = 0;
        while ((j < n) && (columns.at(j).time < time - 1e-9)) ++j;
        double flexRoom, fixedRoom;
        if ((j < n) && (std::fabs(columns.at(j).time - time) < 1e-9)) {
            flexRoom = flexAt[j];
            fixedRoom = fixedAt[j];
        }
        else if (j == 0) {
            flexRoom = flexAt[0];
            fixedRoom = fixedAt[0];
        }
        else {
            // between two columns (or the last one and the barline): by time
            const double t0 = columns.at(j - 1).time;
            const double t1 = (j < n) ? columns.at(j).time : std::max(barTime, t0);
            const double f1 = (j < n) ? flexAt[j] : barFlex;
            const double x1 = (j < n) ? fixedAt[j] : barFixed;
            const double w = (t1 > t0) ? (time - t0) / (t1 - t0) : 0.0;
            flexRoom = flexAt[j - 1] + w * (f1 - flexAt[j - 1]);
            fixedRoom = fixedAt[j - 1] + w * (x1 - fixedAt[j - 1]);
        }
        alignment->SetXRel(xOf(flexRoom, fixedRoom));
        alignment->SetRuleFlex(flexRoom * m_ruleScale);
    }
    if (anchored) {
        for (Object *child : aligner.GetChildren()) vrv_cast<Alignment *>(child)->SetRuleFlex(0.0);
        for (const Column &column : columns) {
            if (!std::isnan(column.anchor)) column.alignment->SetRuleAnchor((int)round(column.anchor * ss));
        }
        if (barAnchor != m_barAnchors.end()) {
            aligner.GetRightBarLineAlignment()->SetRuleAnchor((int)round(barAnchor->second * ss));
        }
        return sums;
    }
    const Column &first = columns.front();
    const double target = firstInSystem ? this->RuleStart(measure) + this->RuleStartShift(measure) : fixedAt[0];
    first.alignment->SetRuleTarget((int)round(target * ss));

    return sums;
}

} // namespace vrv
