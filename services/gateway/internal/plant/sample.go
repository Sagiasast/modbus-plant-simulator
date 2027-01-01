// Package plant turns the plant's registers into engineering values.
package plant

import (
	"encoding/json"
	"fmt"
	"math"
	"time"

	"panel-line-sim/gateway/internal/registers"
)

// Sample is the state of the line at one moment: every measurement of the
// plant and the commands it is working with. This is what the gateway serves
// and records.
//
// Temperatures are in degrees Celsius, powers in kW, heater commands and cure
// as fractions from 0 to 1.
type Sample struct {
	WallTime time.Time `json:"wall_time"`

	SimTime      float64 `json:"sim_time_s"`
	StepCount    uint32  `json:"step_count"`
	StepsPending uint16  `json:"steps_pending"`
	Lockstep     bool    `json:"lockstep"`
	CommTimeout  bool    `json:"comm_timeout"` // the plant has forced its heaters off

	Oven            float64                       `json:"oven_c"`
	Belt            [registers.PressZones]float64 `json:"belt_c"`
	SheetOvenExit   float64                       `json:"sheet_oven_exit_c"`
	SheetLaydown    float64                       `json:"sheet_laydown_c"`
	FaceBottom      float64                       `json:"face_bottom_press_exit_c"`
	FaceTop         float64                       `json:"face_top_press_exit_c"`
	Core            float64                       `json:"core_press_exit_c"`
	CureMin         float64                       `json:"cure_min_press_exit"`
	CureCore        float64                       `json:"cure_core_press_exit"`
	OvenPower       float64                       `json:"oven_power_kw"`
	PressPower      [registers.PressZones]float64 `json:"press_power_kw"`
	LineSpeed       float64                       `json:"line_speed_m_s"`
	Produced        float64                       `json:"produced_m"`
	Overruns        uint16                        `json:"overruns"`
	WorstLatenessMs float64                       `json:"worst_lateness_ms"`
	Commands        Commands                      `json:"commands"`
	// What the controller is asked to hold. null until somebody has set them.
	Setpoints *Setpoints `json:"setpoints"`
	// The foam that was chosen, the one that is being laid, and the one of
	// the panel at the press exit. After a change the three differ for one
	// pass through the press.
	FoamSelected  Foam `json:"foam_selected"`
	FoamLaydown   Foam `json:"foam_laydown"`
	FoamPressExit Foam `json:"foam_press_exit"`

	// What the saw behind the press cuts the strand to and what it takes for
	// good, what it has cut so far, and the strand that has passed it since
	// its last cut.
	PanelLength    float64 `json:"panel_length_m"`
	CureRequired   float64 `json:"cure_required"`
	PanelsCut      uint32  `json:"panels_cut"`
	PanelsRejected uint32  `json:"panels_rejected"`
	StrandPastSaw  float64 `json:"strand_past_saw_m"`
	// The last panels cut, the newest first.
	Panels Panels `json:"panels"`
	// The product along the whole line, not only at its sensors.
	Profile Profile `json:"profile"`
	// Where on the line the foam changes from the one that is being laid to
	// the one before it, in metres from the oven entry. 0 while all the foam
	// on the line is the same.
	FoamFront float64 `json:"foam_front_m"`
}

// CutPanel is one panel as the saw cut it.
type CutPanel struct {
	Length   float64 `json:"length_m"`
	CureMin  float64 `json:"cure_min"` // at its least cured point, as it passed the saw
	Rejected bool    `json:"rejected"` // cut below the required cure
}

// Panels are the cut panels the plant remembers, the newest first. There are
// none until the saw has cut for the first time.
type Panels []CutPanel

// MarshalJSON writes no panels as an empty list, never as null: a reader
// goes through the list without asking first whether there is one.
func (p Panels) MarshalJSON() ([]byte, error) {
	if p == nil {
		return []byte("[]"), nil
	}
	return json.Marshal([]CutPanel(p))
}

// Profile is the product at places along the line, Spacing metres apart, the
// first at the oven entry.
type Profile struct {
	Spacing float64                          `json:"spacing_m"`
	Face    [registers.ProfilePoints]float64 `json:"face_c"`   // bottom sheet or facing
	Core    [registers.ProfilePoints]float64 `json:"core_c"`   // foam mid-plane, the sheet before the lay-down
	CureMin [registers.ProfilePoints]float64 `json:"cure_min"` // at the least cured point through the thickness
}

// PanelSpec is what the saw is asked for: the length it cuts the panels to,
// and the cure a panel needs to be taken for good.
type PanelSpec struct {
	Length       float64 `json:"length_m"`
	CureRequired float64 `json:"cure_required"`
}

// Limits of a panel the saw can be asked for, in metres.
const (
	MinPanelLength = registers.PanelLengthMin / registers.LengthScale
	MaxPanelLength = registers.PanelLengthMax / registers.LengthScale
)

// Validate reports the first value that cannot be meant. The plant refuses
// the same ones.
func (p PanelSpec) Validate() error {
	if !(p.Length >= MinPanelLength && p.Length <= MaxPanelLength) {
		return fmt.Errorf("length_m must be %g to %g", MinPanelLength, MaxPanelLength)
	}
	if !(p.CureRequired >= 0 && p.CureRequired <= 1) {
		return fmt.Errorf("cure_required must be 0 to 1")
	}
	return nil
}

// Registers returns the panel as holding registers, starting at
// registers.HoldingPanelLength.
func (p PanelSpec) Registers() []uint16 {
	return []uint16{
		uint16(math.Round(p.Length * registers.LengthScale)),
		uint16(math.Round(p.CureRequired * registers.FractionScale)),
	}
}

// PanelSpecFromRegisters is the inverse of Registers.
func PanelSpecFromRegisters(raw []uint16) PanelSpec {
	return PanelSpec{
		Length:       float64(raw[0]) / registers.LengthScale,
		CureRequired: float64(raw[1]) / registers.FractionScale,
	}
}

// panelsFromRegisters reads the panels the plant remembers. A place it has
// not filled yet is left out.
func panelsFromRegisters(input []uint16) (Panels, error) {
	panels := make(Panels, 0, registers.PanelsKept)
	for i := 0; i < registers.PanelsKept; i++ {
		var rejected bool
		switch status := input[registers.InputPanelStatus+i]; status {
		case registers.PanelNone:
			continue
		case registers.PanelGood:
		case registers.PanelRejected:
			rejected = true
		default:
			return nil, fmt.Errorf("plant: panel status %d is not in the register map", status)
		}
		panels = append(panels, CutPanel{
			Length:   float64(input[registers.InputPanelLength+i]) / registers.LengthScale,
			CureMin:  float64(input[registers.InputPanelCure+i]) / registers.FractionScale,
			Rejected: rejected,
		})
	}
	return panels, nil
}

// Foam is a foam formulation, by the name the API uses for it.
type Foam string

const (
	FoamNone Foam = "none" // a plant without foam chemistry
	FoamPur  Foam = "pur"
	FoamPir  Foam = "pir"
)

// Register returns the value of the foam register for a foam that can be
// chosen. FoamNone cannot: it is what a plant without chemistry reports.
func (f Foam) Register() (uint16, error) {
	switch f {
	case FoamPur:
		return registers.FoamPur, nil
	case FoamPir:
		return registers.FoamPir, nil
	}
	return 0, fmt.Errorf("foam must be %q or %q", FoamPur, FoamPir)
}

func foamFromRegister(raw uint16) (Foam, error) {
	switch raw {
	case registers.FoamNone:
		return FoamNone, nil
	case registers.FoamPur:
		return FoamPur, nil
	case registers.FoamPir:
		return FoamPir, nil
	}
	return "", fmt.Errorf("plant: foam %d is not in the register map", raw)
}

// Setpoints are the recipe of the line. The plant keeps them in holding
// registers and the controller reads them every cycle, so they can be changed
// while it runs.
type Setpoints struct {
	LineSpeed float64                       `json:"line_speed_m_s"`
	Oven      float64                       `json:"oven_c"`
	Belt      [registers.PressZones]float64 `json:"belt_c"`
}

// Limits of what can be asked for. The temperatures are the range the
// controller accepts; the plant clamps the line speed to what the line can do.
const (
	MaxLineSpeed   = 1.0   // m/s
	MinTemperature = 0.0   // degC
	MaxTemperature = 200.0 // degC
)

// Validate reports the first setpoint that cannot be meant.
func (s Setpoints) Validate() error {
	if !(s.LineSpeed >= 0 && s.LineSpeed <= MaxLineSpeed) {
		return fmt.Errorf("line_speed_m_s must be 0 to %g", MaxLineSpeed)
	}
	if !(s.Oven >= MinTemperature && s.Oven <= MaxTemperature) {
		return fmt.Errorf("oven_c must be %g to %g", MinTemperature, MaxTemperature)
	}
	for _, belt := range s.Belt {
		if !(belt >= MinTemperature && belt <= MaxTemperature) {
			return fmt.Errorf("belt_c must be %g to %g", MinTemperature, MaxTemperature)
		}
	}
	return nil
}

// Registers returns the setpoints as holding registers, starting at
// registers.HoldingSetpointLineSpeed.
func (s Setpoints) Registers() []uint16 {
	kelvin := func(celsius float64) uint16 {
		return uint16(math.Round((celsius + zeroCelsius) * registers.TemperatureScale))
	}
	out := []uint16{uint16(math.Round(s.LineSpeed * registers.SpeedScale)), kelvin(s.Oven)}
	for _, belt := range s.Belt {
		out = append(out, kelvin(belt))
	}
	return out
}

// SetpointsFromRegisters is the inverse of Registers. It returns nil if the
// temperatures are all 0: nobody has set them yet.
func SetpointsFromRegisters(raw []uint16) *Setpoints {
	unset := true
	for _, value := range raw[1:] {
		unset = unset && value == 0
	}
	if unset {
		return nil
	}
	s := &Setpoints{LineSpeed: float64(raw[0]) / registers.SpeedScale, Oven: celsius(raw[1])}
	for z := range s.Belt {
		s.Belt[z] = celsius(raw[2+z])
	}
	return s
}

// Commands are the holding registers: what the controller has asked for and
// how the plant is set up.
type Commands struct {
	LineSpeed   float64                       `json:"line_speed_m_s"`
	OvenHeater  float64                       `json:"oven_heater"`
	PressHeater [registers.PressZones]float64 `json:"press_heater"`
	RunMode     uint16                        `json:"run_mode"`
	TimeScale   float64                       `json:"time_scale"`
	CommTimeout float64                       `json:"comm_timeout_s"`
}

const zeroCelsius = 273.15

// round keeps n decimals: a register has a fixed resolution, and the float
// arithmetic of the conversion should not add digits to it.
func round(value float64, decimals int) float64 {
	p := math.Pow(10, float64(decimals))
	return math.Round(value*p) / p
}

func celsius(raw uint16) float64 {
	return round(float64(raw)/registers.TemperatureScale-zeroCelsius, 2)
}

func word32(raw []uint16, at int) uint32 {
	return uint32(raw[at])<<16 | uint32(raw[at+1]) // high word first
}

// Decode converts a full image of input and holding registers.
func Decode(input, holding []uint16, at time.Time) (Sample, error) {
	if len(input) != registers.InputCount || len(holding) != registers.HoldingCount {
		return Sample{}, fmt.Errorf("plant: got %d input and %d holding registers, want %d and %d",
			len(input), len(holding), registers.InputCount, registers.HoldingCount)
	}
	if input[registers.InputMapVersion] != registers.MapVersion {
		return Sample{}, fmt.Errorf("plant: register map version %d, this gateway speaks version %d",
			input[registers.InputMapVersion], registers.MapVersion)
	}
	var foam [3]Foam
	for i, raw := range []uint16{holding[registers.HoldingFoam], input[registers.InputFoamLaydown], input[registers.InputFoamPressExit]} {
		var err error
		if foam[i], err = foamFromRegister(raw); err != nil {
			return Sample{}, err
		}
	}
	panels, err := panelsFromRegisters(input)
	if err != nil {
		return Sample{}, err
	}
	spec := PanelSpecFromRegisters(holding[registers.HoldingPanelLength : registers.HoldingPanelLength+2])
	status := input[registers.InputStatus]
	s := Sample{
		WallTime:        at,
		SimTime:         float64(word32(input, registers.InputSimTime)) / registers.SimTimeScale,
		StepCount:       word32(input, registers.InputStepCount),
		StepsPending:    input[registers.InputStepsPending],
		Lockstep:        status&registers.StatusLockstep != 0,
		CommTimeout:     status&registers.StatusCommTimeout != 0,
		Oven:            celsius(input[registers.InputOvenTemperature]),
		SheetOvenExit:   celsius(input[registers.InputSheetOvenExit]),
		SheetLaydown:    celsius(input[registers.InputSheetLaydown]),
		FaceBottom:      celsius(input[registers.InputFaceBottomPressExit]),
		FaceTop:         celsius(input[registers.InputFaceTopPressExit]),
		Core:            celsius(input[registers.InputCorePressExit]),
		CureMin:         float64(input[registers.InputCureMinPressExit]) / registers.FractionScale,
		CureCore:        float64(input[registers.InputCureCorePressExit]) / registers.FractionScale,
		OvenPower:       round(float64(input[registers.InputOvenPower])/registers.PowerScale/1000, 2),
		LineSpeed:       float64(input[registers.InputLineSpeedActual]) / registers.SpeedScale,
		Produced:        float64(word32(input, registers.InputProducedLength)) / registers.LengthScale,
		Overruns:        input[registers.InputOverruns],
		WorstLatenessMs: round(float64(input[registers.InputWorstLateness])/registers.LatenessScale*1000, 1),
		Commands: Commands{
			LineSpeed:   float64(holding[registers.HoldingLineSpeed]) / registers.SpeedScale,
			OvenHeater:  float64(holding[registers.HoldingOvenHeater]) / registers.FractionScale,
			RunMode:     holding[registers.HoldingRunMode],
			TimeScale:   float64(holding[registers.HoldingTimeScale]) / registers.TimeScaleScale,
			CommTimeout: float64(holding[registers.HoldingCommTimeout]) / registers.TimeoutScale,
		},
		Setpoints: SetpointsFromRegisters(
			holding[registers.HoldingSetpointLineSpeed : registers.HoldingSetpointLineSpeed+2+registers.PressZones]),
		FoamSelected:  foam[0],
		FoamLaydown:   foam[1],
		FoamPressExit: foam[2],

		PanelLength:    spec.Length,
		CureRequired:   spec.CureRequired,
		PanelsCut:      word32(input, registers.InputPanelsCut),
		PanelsRejected: word32(input, registers.InputPanelsRejected),
		StrandPastSaw:  float64(input[registers.InputStrandPastSaw]) / registers.LengthScale,
		Panels:         panels,
		Profile:        Profile{Spacing: registers.ProfileSpacing},
		FoamFront:      float64(input[registers.InputFoamFront]) / registers.LengthScale,
	}
	for i := 0; i < registers.ProfilePoints; i++ {
		s.Profile.Face[i] = celsius(input[registers.InputProfileFace+i])
		s.Profile.Core[i] = celsius(input[registers.InputProfileCore+i])
		s.Profile.CureMin[i] = float64(input[registers.InputProfileCure+i]) / registers.FractionScale
	}
	for z := 0; z < registers.PressZones; z++ {
		s.Belt[z] = celsius(input[registers.InputBeltTemperature+z])
		s.PressPower[z] = round(float64(input[registers.InputPressPower+z])/registers.PowerScale/1000, 2)
		s.Commands.PressHeater[z] = float64(holding[registers.HoldingPressHeater+z]) / registers.FractionScale
	}
	return s, nil
}
