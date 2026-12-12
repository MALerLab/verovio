/////////////////////////////////////////////////////////////////////////////
// Name:        calcalignmentxposfunctor.h
// Author:      David Bauer
// Created:     2023
// Copyright (c) Authors and others. All rights reserved.
/////////////////////////////////////////////////////////////////////////////

#ifndef __VRV_CALCALIGNMENTXPOSFUNCTOR_H__
#define __VRV_CALCALIGNMENTXPOSFUNCTOR_H__

#include "functor.h"

#include <map>

namespace vrv {

//----------------------------------------------------------------------------
// CalcAlignmentXPosFunctor
//----------------------------------------------------------------------------

/**
 * This class calculates the position of the Alignment.
 * Looks at the time difference from the previous Alignment.
 */
class CalcAlignmentXPosFunctor : public DocFunctor {
public:
    /**
     * @name Constructors, destructors
     */
    ///@{
    CalcAlignmentXPosFunctor(Doc *doc);
    virtual ~CalcAlignmentXPosFunctor() = default;
    ///@}

    /*
     * Abstract base implementation
     */
    bool ImplementsEndInterface() const override { return false; }

    /*
     * Getter and setter for the longest note duration
     */
    ///@{
    int GetLongestActualDur() const { return m_longestActualDur; }
    void SetLongestActualDur(data_DURATION dur) { m_longestActualDur = dur; }
    ///@}

    /*
     * Functor interface
     */
    ///@{
    FunctorCode VisitAlignment(Alignment *alignment) override;
    FunctorCode VisitMeasure(Measure *measure) override;
    FunctorCode VisitMeasureAligner(MeasureAligner *measureAligner) override;
    FunctorCode VisitSystem(System *system) override;
    ///@}

    /**
     * Ruled spacing (fakeverovio): what a measure takes, the duration rooms (``flex``, a quarter note's room is 1
     * before justification) and the fixed rooms (``fixed``, staff spaces).
     */
    struct RuleSums {
        double flex = 0.0;
        double fixed = 0.0;
    };

protected:
    //
private:
    /**
     * Ruled spacing (fakeverovio): the rooms of the measure; with ``apply``, also set the x of its alignments,
     * m_ruleScale drawing units to a unit of duration room, and the target of its first column.
     */
    RuleSums RuleSpace(Measure *measure, bool apply);
    /** Ruled spacing: staff spaces from the system's start to its first column. */
    double RuleStart(Measure *measure) const;
    /** Ruled spacing: the play of a step (log factor): given (spacingRuleSteps) or drawn */
    double RuleStep(Measure *measure, int step, const std::vector<std::string> &ids, bool bar) const;
    /** Ruled spacing: the play of a system's start (staff spaces), for the measure that opens it */
    double RuleStartShift(Measure *measure) const;
    /** Ruled spacing: the play of the step from a barline to the measure's first column (staff spaces added) */
    double RuleHeadShift(Measure *measure, const std::vector<std::string> &ids) const;

public:
    //
private:
    // Ruled spacing: drawing units to a unit of duration room in the current system
    double m_ruleScale;
    // Ruled spacing anchors (spacingRuleAnchors): staff spaces from the system's start, by note and by measure id
    std::map<std::string, double> m_noteAnchors;
    std::map<std::string, double> m_barAnchors;
    // Ruled spacing play given (spacingRuleSteps), and each measure's place in the document (the key of a drawn play)
    std::map<std::string, double> m_stepNotes;
    std::map<std::string, double> m_stepBars;
    std::map<std::string, double> m_stepStarts;
    std::map<const Measure *, int> m_measureIndex;
    std::map<const Object *, int> m_systemIndex;
    // The previous time position
    Fraction m_previousTime;
    // The previous x rel position
    int m_previousXRel;
    // Duration of the longest note
    data_DURATION m_longestActualDur;
    // The estimated justification ratio of the system
    double m_estimatedJustificationRatio;
    // The last alignment that was not timestamp-only
    Alignment *m_lastNonTimestamp;
    // The list of timestamp-only alignments that need to be adjusted
    std::list<Alignment *> m_timestamps;
    // The MeasureAligner
    MeasureAligner *m_measureAligner;
};

} // namespace vrv

#endif // __VRV_CALCALIGNMENTXPOSFUNCTOR_H__
