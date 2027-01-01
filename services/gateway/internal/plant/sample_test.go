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

	holding = []uint16{100, 5422, 766, 188, 145, 1, 0, 100, 50, 100, 33315, 32815, 33315, 33315, registers.FoamPir}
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

	sample := Sample{WallTime: time.Unix(1, 0), Setpoints: &Setpoints{}}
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
