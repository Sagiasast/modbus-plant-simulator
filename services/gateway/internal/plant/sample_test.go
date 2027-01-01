package plant

import (
	"encoding/json"
	"math"
	"os"
	"reflect"
	"testing"
	"time"

	"panel-line-sim/gateway/internal/registers"
)

// The registers of the reference run at 1.5 h, as the plant sent them.
func referenceRegisters() (input, holding []uint16) {
	input = make([]uint16, registers.InputCount)
	input[registers.InputMapVersion] = registers.MapVersion
	input[registers.InputStatus] = registers.StatusLockstep
	input[registers.InputSimTime], input[registers.InputSimTime+1] = 0x0052, 0x65C0 // 5 400 000 ms
	input[registers.InputStepCount+1] = 54000
	input[registers.InputOvenTemperature] = 33315
	input[registers.InputBeltTemperature] = 32815
	input[registers.InputBeltTemperature+1] = 33315
	input[registers.InputBeltTemperature+2] = 33316
	input[registers.InputSheetOvenExit] = 32718
	input[registers.InputSheetLaydown] = 32217
	input[registers.InputFaceBottomPressExit] = 33367
	input[registers.InputFaceTopPressExit] = 33367
	input[registers.InputCorePressExit] = 42412
	input[registers.InputCureMinPressExit] = 9036
	input[registers.InputCureCorePressExit] = 10000
	input[registers.InputOvenPower] = 1627
	input[registers.InputPressPower] = 306
	input[registers.InputPressPower+1] = 75
	input[registers.InputPressPower+2] = 58
	input[registers.InputLineSpeedActual] = 100
	input[registers.InputProducedLength+1] = 54000 // cm
	input[registers.InputOverruns] = 3
	input[registers.InputWorstLateness] = 12
	// A change of foam under way: PIR is laid, PUR still leaves the press.
	input[registers.InputFoamLaydown] = registers.FoamPir
	input[registers.InputFoamPressExit] = registers.FoamPur
	// The front between them is 13.5 m into the line.
	input[registers.InputFoamFront] = 1350
	// The saw: 178 panels so far, and 1.42 m of the next one.
	input[registers.InputPanelsCut], input[registers.InputPanelsCut+1] = 0x0001, 0x0002 // 65 538
	input[registers.InputPanelsRejected+1] = 9
	input[registers.InputStrandPastSaw] = 142
	// It remembers three: the last one was cut to the new length, the one
	// before it was rejected. The fourth place is still empty.
	for i, panel := range [][3]uint16{
		{450, 9036, registers.PanelGood},
		{300, 8712, registers.PanelRejected},
		{300, 9104, registers.PanelGood},
		{0, 0, registers.PanelNone},
	} {
		input[registers.InputPanelLength+i] = panel[0]
		input[registers.InputPanelCure+i] = panel[1]
		input[registers.InputPanelStatus+i] = panel[2]
	}
	// Profiles that say where each point is: 20 degC at the oven entry and
	// one degree more with every point, the core ten above the face.
	for i := 0; i < registers.ProfilePoints; i++ {
		input[registers.InputProfileFace+i] = uint16(29315 + 100*i)
		input[registers.InputProfileCore+i] = uint16(30315 + 100*i)
		input[registers.InputProfileCure+i] = uint16(400 * i)
	}

	holding = []uint16{100, 5422, 766, 188, 145, 1, 0, 100, 50, 100, 33315, 32815, 33315, 33315, registers.FoamPir, 450, 8500}
	return input, holding
}

func TestDecodesEveryRegister(t *testing.T) {
	input, holding := referenceRegisters()
	at := time.Date(2026, 12, 31, 12, 0, 0, 0, time.UTC)
	got, err := Decode(input, holding, at)
	if err != nil {
		t.Fatal(err)
	}
	want := Sample{
		WallTime:        at,
		SimTime:         5400,
		StepCount:       54000,
		Lockstep:        true,
		Oven:            60,
		Belt:            [3]float64{55, 60, 60.01},
		SheetOvenExit:   54.03,
		SheetLaydown:    49.02,
		FaceBottom:      60.52,
		FaceTop:         60.52,
		Core:            150.97,
		CureMin:         0.9036,
		CureCore:        1,
		OvenPower:       16.27,
		PressPower:      [3]float64{3.06, 0.75, 0.58},
		LineSpeed:       0.1,
		Produced:        540,
		Overruns:        3,
		WorstLatenessMs: 1.2,
		Commands: Commands{
			LineSpeed:   0.1,
			OvenHeater:  0.5422,
			PressHeater: [3]float64{0.0766, 0.0188, 0.0145},
			RunMode:     registers.ModeLockstep,
			TimeScale:   1,
			CommTimeout: 5,
		},
		Setpoints:     &Setpoints{LineSpeed: 0.1, Oven: 60, Belt: [3]float64{55, 60, 60}},
		FoamSelected:  FoamPir,
		FoamLaydown:   FoamPir,
		FoamPressExit: FoamPur,

		PanelLength:    4.5,
		CureRequired:   0.85,
		PanelsCut:      65538,
		PanelsRejected: 9,
		StrandPastSaw:  1.42,
		Panels: Panels{
			{Length: 4.5, CureMin: 0.9036},
			{Length: 3, CureMin: 0.8712, Rejected: true},
			{Length: 3, CureMin: 0.9104},
		},
		Profile:   Profile{Spacing: 2},
		FoamFront: 13.5,
	}
	for i := 0; i < registers.ProfilePoints; i++ {
		want.Profile.Face[i] = float64(20 + i)
		want.Profile.Core[i] = float64(30 + i)
		want.Profile.CureMin[i] = round(0.04*float64(i), 4)
	}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("got\n%+v\nwant\n%+v", got, want)
	}
}

func TestDecodesTheTimeoutBit(t *testing.T) {
	input, holding := referenceRegisters()
	input[registers.InputStatus] = registers.StatusCommTimeout
	got, err := Decode(input, holding, time.Time{})
	if err != nil || !got.CommTimeout || got.Lockstep {
		t.Fatalf("%+v, %v", got, err)
	}
}

// A plant with another register map would be decoded into nonsense.
func TestRefusesAnotherMapVersion(t *testing.T) {
	input, holding := referenceRegisters()
	input[registers.InputMapVersion] = registers.MapVersion + 1
	if _, err := Decode(input, holding, time.Time{}); err == nil {
		t.Fatal("accepted")
	}
}

func TestRefusesAnIncompleteImage(t *testing.T) {
	input, holding := referenceRegisters()
	if _, err := Decode(input[:10], holding, time.Time{}); err == nil {
		t.Fatal("short input accepted")
	}
	if _, err := Decode(input, holding[:3], time.Time{}); err == nil {
		t.Fatal("short holding accepted")
	}
}

// A plant that was just started holds zeros where the setpoints go.
func TestSetpointsAreNullUntilSomebodySetsThem(t *testing.T) {
	input, holding := referenceRegisters()
	for i := registers.HoldingSetpointLineSpeed; i < registers.HoldingSetpointBelt+registers.PressZones; i++ {
		holding[i] = 0
	}
	got, err := Decode(input, holding, time.Time{})
	if err != nil || got.Setpoints != nil {
		t.Fatalf("%+v, %v", got.Setpoints, err)
	}
	// A stopped line with temperatures set is a real recipe.
	holding[registers.HoldingSetpointOven] = 33315
	if got, _ := Decode(input, holding, time.Time{}); got.Setpoints == nil || got.Setpoints.LineSpeed != 0 {
		t.Fatalf("%+v", got.Setpoints)
	}
}

func TestSetpointsGoToRegistersAndBack(t *testing.T) {
	sp := Setpoints{LineSpeed: 0.15, Oven: 65, Belt: [3]float64{60, 65, 70.5}}
	raw := sp.Registers()
	if want := []uint16{150, 33815, 33315, 33815, 34365}; !reflect.DeepEqual(raw, want) {
		t.Fatalf("registers %v, want %v", raw, want)
	}
	if back := SetpointsFromRegisters(raw); back == nil || *back != sp {
		t.Fatalf("back %+v", back)
	}
	// What a register cannot hold is rounded, not cut off.
	if raw := (Setpoints{Oven: 59.999}).Registers(); raw[1] != 33315 {
		t.Fatalf("59.999 degC became %d", raw[1])
	}
}

func TestSetpointsHaveARangeThatMakesSense(t *testing.T) {
	good := Setpoints{LineSpeed: 0.1, Oven: 60, Belt: [3]float64{55, 60, 60}}
	if err := good.Validate(); err != nil {
		t.Fatal(err)
	}
	if err := (Setpoints{}).Validate(); err != nil { // a stopped line at 0 degC
		t.Fatal(err)
	}
	nan := math.NaN()
	bad := map[string]Setpoints{
		"reverse":       {LineSpeed: -0.1, Oven: 60, Belt: good.Belt},
		"far too fast":  {LineSpeed: 5, Oven: 60, Belt: good.Belt},
		"oven on fire":  {LineSpeed: 0.1, Oven: 600, Belt: good.Belt},
		"frozen belt":   {LineSpeed: 0.1, Oven: 60, Belt: [3]float64{55, -40, 60}},
		"not a number":  {LineSpeed: 0.1, Oven: nan, Belt: good.Belt},
		"speed missing": {LineSpeed: nan, Oven: 60, Belt: good.Belt},
	}
	for name, sp := range bad {
		if sp.Validate() == nil {
			t.Errorf("%s: accepted", name)
		}
	}
}

// shape reduces JSON to what a reader of it relies on: the names, and what
// kind of value each holds.
func shape(value any) any {
	switch v := value.(type) {
	case map[string]any:
		out := map[string]any{}
		for key, inner := range v {
			out[key] = shape(inner)
		}
		return out
	case []any:
		out := make([]any, len(v))
		for i, inner := range v {
			out[i] = shape(inner)
		}
		return out
	case float64:
		return "number"
	case bool:
		return "boolean"
	case string:
		return "string"
	default:
		return "null"
	}
}

// The dashboard is written in another language and reads a sample by the
// names of its fields. Its tests read the same file, so a field that is
// renamed, added or removed here fails on one side or the other.
func TestASampleHasTheShapeTheDashboardReads(t *testing.T) {
	const path = "../../../dashboard/tests/sample.json"
	text, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("the dashboard's sample is part of this test: %v", err)
	}
	var want any
	if err := json.Unmarshal(text, &want); err != nil {
		t.Fatalf("%s: %v", path, err)
	}

	// As many panels as the file has: the list grows with the cuts, and one
	// panel has the shape of every other.
	panels, _ := want.(map[string]any)["panels"].([]any)
	if len(panels) == 0 {
		t.Fatalf("%s has no panels, so it does not show what one looks like", path)
	}
	sample := Sample{WallTime: time.Unix(1, 0), Setpoints: &Setpoints{}, Panels: make(Panels, len(panels))}
	encoded, err := json.Marshal(sample)
	if err != nil {
		t.Fatal(err)
	}
	var got any
	if err := json.Unmarshal(encoded, &got); err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(shape(got), shape(want)) {
		t.Errorf("a sample no longer has the shape of %s\n got: %v\nwant: %v", path, shape(got), shape(want))
	}
}

func TestAFoamIsNamedAndOnlyARealOneCanBeChosen(t *testing.T) {
	for foam, want := range map[Foam]uint16{FoamPur: registers.FoamPur, FoamPir: registers.FoamPir} {
		if got, err := foam.Register(); err != nil || got != want {
			t.Errorf("%s: %d, %v", foam, got, err)
		}
	}
	for _, foam := range []Foam{FoamNone, "", "PUR", "epoxy"} {
		if _, err := foam.Register(); err == nil {
			t.Errorf("%q can be chosen", foam)
		}
	}
}

func TestAPlantWithoutChemistryReportsNoFoam(t *testing.T) {
	input, holding := referenceRegisters()
	input[registers.InputFoamLaydown] = registers.FoamNone
	input[registers.InputFoamPressExit] = registers.FoamNone
	holding[registers.HoldingFoam] = registers.FoamNone
	got, err := Decode(input, holding, time.Time{})
	if err != nil || got.FoamSelected != FoamNone || got.FoamLaydown != FoamNone || got.FoamPressExit != FoamNone {
		t.Fatalf("%+v, %v", got, err)
	}
}

// A foam this gateway has no name for is not passed on as something else.
func TestRefusesAFoamThatIsNotInTheMap(t *testing.T) {
	for _, address := range []int{registers.InputFoamLaydown, registers.InputFoamPressExit} {
		input, holding := referenceRegisters()
		input[address] = 3
		if _, err := Decode(input, holding, time.Time{}); err == nil {
			t.Errorf("input %d: accepted", address)
		}
	}
	input, holding := referenceRegisters()
	holding[registers.HoldingFoam] = 9
	if _, err := Decode(input, holding, time.Time{}); err == nil {
		t.Error("holding: accepted")
	}
}

// ---- the saw ----------------------------------------------------------------------------

func TestBeforeTheFirstCutThereAreNoPanels(t *testing.T) {
	input, holding := referenceRegisters()
	for i := 0; i < registers.PanelsKept; i++ {
		input[registers.InputPanelLength+i] = 0
		input[registers.InputPanelCure+i] = 0
		input[registers.InputPanelStatus+i] = registers.PanelNone
	}
	got, err := Decode(input, holding, time.Time{})
	if err != nil || got.Panels == nil || len(got.Panels) != 0 {
		t.Fatalf("%#v, %v", got.Panels, err)
	}
	// A reader goes through the list without asking whether there is one:
	// it is empty, not null. Also in a sample that was never decoded.
	for name, sample := range map[string]Sample{"decoded": got, "empty": {}} {
		text, err := json.Marshal(sample)
		if err != nil {
			t.Fatal(err)
		}
		var back map[string]any
		if err := json.Unmarshal(text, &back); err != nil {
			t.Fatal(err)
		}
		if list, ok := back["panels"].([]any); !ok || len(list) != 0 {
			t.Errorf("%s: panels is %#v", name, back["panels"])
		}
	}
}

func TestAllThePanelsThePlantRemembersAreServed(t *testing.T) {
	input, holding := referenceRegisters()
	input[registers.InputPanelLength+3] = 1200
	input[registers.InputPanelCure+3] = 0 // cut from the bare sheets of a start-up
	input[registers.InputPanelStatus+3] = registers.PanelRejected
	got, err := Decode(input, holding, time.Time{})
	if err != nil || len(got.Panels) != registers.PanelsKept {
		t.Fatalf("%+v, %v", got.Panels, err)
	}
	if last := got.Panels[3]; last != (CutPanel{Length: 12, CureMin: 0, Rejected: true}) {
		t.Fatalf("%+v", last)
	}
}

// A status this gateway has no name for is not passed on as good or bad.
func TestRefusesAPanelStatusThatIsNotInTheMap(t *testing.T) {
	for i := 0; i < registers.PanelsKept; i++ {
		input, holding := referenceRegisters()
		input[registers.InputPanelStatus+i] = 3
		if _, err := Decode(input, holding, time.Time{}); err == nil {
			t.Errorf("panel %d: accepted", i)
		}
	}
}

func TestAProfileHasAPointEveryTwoMetres(t *testing.T) {
	input, holding := referenceRegisters()
	got, err := Decode(input, holding, time.Time{})
	if err != nil {
		t.Fatal(err)
	}
	text, _ := json.Marshal(got.Profile)
	var back map[string]any
	if err := json.Unmarshal(text, &back); err != nil {
		t.Fatal(err)
	}
	if back["spacing_m"] != 2.0 {
		t.Fatalf("spacing %v", back["spacing_m"])
	}
	for _, name := range []string{"face_c", "core_c", "cure_min"} {
		if list, _ := back[name].([]any); len(list) != 23 {
			t.Errorf("%s has %d points", name, len(list))
		}
	}
	// The last point is the end of the line, 44 m from the oven entry.
	if got.Profile.Face[22] != 42 || got.Profile.Core[22] != 52 || got.Profile.CureMin[22] != 0.88 {
		t.Fatalf("%+v", got.Profile)
	}
}

func TestALineWithOneFoamHasNoFront(t *testing.T) {
	input, holding := referenceRegisters()
	input[registers.InputFoamFront] = 0
	if got, err := Decode(input, holding, time.Time{}); err != nil || got.FoamFront != 0 {
		t.Fatalf("%v, %v", got.FoamFront, err)
	}
}

func TestAPanelGoesToRegistersAndBack(t *testing.T) {
	spec := PanelSpec{Length: 4.5, CureRequired: 0.85}
	raw := spec.Registers()
	if want := []uint16{450, 8500}; !reflect.DeepEqual(raw, want) {
		t.Fatalf("registers %v, want %v", raw, want)
	}
	if back := PanelSpecFromRegisters(raw); back != spec {
		t.Fatalf("back %+v", back)
	}
	// What a register cannot hold is rounded, not cut off.
	if raw := (PanelSpec{Length: 2.999, CureRequired: 0.89999}).Registers(); raw[0] != 300 || raw[1] != 9000 {
		t.Fatalf("2.999 m at 0.89999 became %v", raw)
	}
}

func TestAPanelHasARangeTheSawCanCut(t *testing.T) {
	for _, good := range []PanelSpec{{3, 0.9}, {2, 0}, {12, 1}} {
		if err := good.Validate(); err != nil {
			t.Errorf("%+v: %v", good, err)
		}
	}
	nan := math.NaN()
	bad := map[string]PanelSpec{
		"too short":       {1.99, 0.9},
		"too long":        {12.01, 0.9},
		"no length":       {0, 0.9},
		"not a length":    {nan, 0.9},
		"more than cured": {3, 1.01},
		"less than none":  {3, -0.01},
		"not a cure":      {3, nan},
	}
	for name, spec := range bad {
		if spec.Validate() == nil {
			t.Errorf("%s: accepted", name)
		}
	}
	// Whatever passes fits the range the plant takes.
	for _, spec := range []PanelSpec{{2, 0}, {12, 1}} {
		raw := spec.Registers()
		if raw[0] < registers.PanelLengthMin || raw[0] > registers.PanelLengthMax || raw[1] > registers.FractionScale {
			t.Errorf("%+v became %v", spec, raw)
		}
	}
}
