#include "Commands/BlueprintGraph/AutoCombat.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetMathLibrary.h"
#include "Kismet/KismetSystemLibrary.h"
#include "GameFramework/Actor.h"
#include "K2Node_Event.h"
#include "K2Node_CallFunction.h"
#include "K2Node_DynamicCast.h"
#include "K2Node_IfThenElse.h"
#include "K2Node_VariableGet.h"
#include "K2Node_VariableSet.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "EditorAssetLibrary.h"
#include "Misc/Paths.h"

namespace
{
    constexpr int32 COMBAT_GRAPH_Y_BASE = 1000;

    UBlueprint* LoadBlueprintByName(const FString& Name)
    {
        FString Path = Name;
        if (!Path.StartsWith(TEXT("/")))
        {
            Path = TEXT("/Game/Blueprints/") + Path;
        }
        if (!Path.Contains(TEXT(".")))
        {
            Path += TEXT(".") + FPaths::GetBaseFilename(Path);
        }
        UBlueprint* BP = LoadObject<UBlueprint>(nullptr, *Path);
        if (!BP && UEditorAssetLibrary::DoesAssetExist(Path))
        {
            BP = Cast<UBlueprint>(UEditorAssetLibrary::LoadAsset(Path));
        }
        return BP;
    }

    UClass* ResolveTargetClass(const FString& ClassName)
    {
        FString BPName = ClassName;
        if (BPName.EndsWith(TEXT("_C")))
        {
            BPName = BPName.LeftChop(2);
        }
        UBlueprint* TargetBP = LoadBlueprintByName(BPName);
        if (TargetBP && TargetBP->GeneratedClass)
        {
            return TargetBP->GeneratedClass;
        }
        return nullptr;
    }

    UEdGraphPin* FindPin(UK2Node* Node, FName PinName, EEdGraphPinDirection Direction)
    {
        if (!Node)
        {
            return nullptr;
        }
        for (UEdGraphPin* Pin : Node->Pins)
        {
            if (Pin && Pin->PinName == PinName && Pin->Direction == Direction)
            {
                return Pin;
            }
        }
        return nullptr;
    }

    UEdGraphPin* FindPinByCategory(UK2Node* Node, const FName& Category, EEdGraphPinDirection Direction, int32 SkipCount = 0)
    {
        if (!Node)
        {
            return nullptr;
        }
        int32 Seen = 0;
        for (UEdGraphPin* Pin : Node->Pins)
        {
            if (Pin && Pin->PinType.PinCategory == Category && Pin->Direction == Direction)
            {
                if (Seen == SkipCount)
                {
                    return Pin;
                }
                ++Seen;
            }
        }
        return nullptr;
    }

    void PurgeCombatNodes(UEdGraph* Graph)
    {
        // Remove:
        //  - any node in the combat zone (Y >= COMBAT_GRAPH_Y_BASE)
        //  - ALL ReceiveTick events in the graph (avoids "duplicate ReceiveTick" compile error
        //    from earlier Tick nodes placed elsewhere by add_event_node or prior runs)
        TArray<UEdGraphNode*> ToRemove;
        for (UEdGraphNode* Node : Graph->Nodes)
        {
            if (!Node) continue;
            bool bRemove = false;
            if (Node->NodePosY >= COMBAT_GRAPH_Y_BASE)
            {
                bRemove = true;
            }
            else if (UK2Node_Event* EventNode = Cast<UK2Node_Event>(Node))
            {
                if (EventNode->EventReference.GetMemberName() == FName(TEXT("ReceiveTick")))
                {
                    bRemove = true;
                }
            }
            if (bRemove)
            {
                ToRemove.Add(Node);
            }
        }
        for (UEdGraphNode* Node : ToRemove)
        {
            Node->BreakAllNodeLinks();
            Graph->RemoveNode(Node);
        }
    }

    UK2Node_Event* FindTickEventBelow(UEdGraph* Graph, int32 YThreshold)
    {
        for (UEdGraphNode* Node : Graph->Nodes)
        {
            if (UK2Node_Event* EventNode = Cast<UK2Node_Event>(Node))
            {
                if (EventNode->EventReference.GetMemberName() == FName(TEXT("ReceiveTick")) && EventNode->NodePosY >= YThreshold)
                {
                    return EventNode;
                }
            }
        }
        return nullptr;
    }

    UK2Node_Event* CreateTickEvent(UEdGraph* Graph, int32 PosX, int32 PosY)
    {
        UK2Node_Event* Tick = NewObject<UK2Node_Event>(Graph);
        Tick->EventReference.SetExternalMember(FName(TEXT("ReceiveTick")), AActor::StaticClass());
        Tick->bOverrideFunction = true;
        Tick->NodePosX = PosX;
        Tick->NodePosY = PosY;
        Graph->AddNode(Tick, true, false);
        Tick->CreateNewGuid();
        Tick->PostPlacedNewNode();
        Tick->AllocateDefaultPins();
        return Tick;
    }

    UK2Node_IfThenElse* CreateBranch(UEdGraph* Graph, int32 PosX, int32 PosY)
    {
        UK2Node_IfThenElse* Node = NewObject<UK2Node_IfThenElse>(Graph);
        Node->NodePosX = PosX;
        Node->NodePosY = PosY;
        Graph->AddNode(Node, true, false);
        Node->CreateNewGuid();
        Node->PostPlacedNewNode();
        Node->AllocateDefaultPins();
        return Node;
    }

    UK2Node_DynamicCast* CreateDynamicCast(UEdGraph* Graph, UClass* TargetClass, int32 PosX, int32 PosY)
    {
        UK2Node_DynamicCast* Node = NewObject<UK2Node_DynamicCast>(Graph);
        // CRITICAL: set TargetType BEFORE AllocateDefaultPins
        Node->TargetType = TargetClass;
        Node->NodePosX = PosX;
        Node->NodePosY = PosY;
        Graph->AddNode(Node, true, false);
        Node->CreateNewGuid();
        Node->PostPlacedNewNode();
        Node->AllocateDefaultPins();
        return Node;
    }

    UK2Node_CallFunction* CreateCallFunction(UEdGraph* Graph, UClass* Class, FName FunctionName, int32 PosX, int32 PosY)
    {
        if (!Class)
        {
            UE_LOG(LogTemp, Warning, TEXT("AutoCombat: CreateCallFunction: Class is null"));
            return nullptr;
        }
        UFunction* Func = Class->FindFunctionByName(FunctionName);
        if (!Func)
        {
            UE_LOG(LogTemp, Warning, TEXT("AutoCombat: CreateCallFunction: Function '%s' not found on class '%s'"), *FunctionName.ToString(), *Class->GetName());
            return nullptr;
        }
        UK2Node_CallFunction* Node = NewObject<UK2Node_CallFunction>(Graph);
        Node->SetFromFunction(Func);
        Node->NodePosX = PosX;
        Node->NodePosY = PosY;
        Graph->AddNode(Node, true, false);
        Node->CreateNewGuid();
        Node->PostPlacedNewNode();
        Node->AllocateDefaultPins();
        return Node;
    }

    UK2Node_VariableGet* CreateVariableGet(UEdGraph* Graph, UClass* OwnerClass, FName VarName, int32 PosX, int32 PosY)
    {
        UK2Node_VariableGet* Node = NewObject<UK2Node_VariableGet>(Graph);
        Node->VariableReference.SetExternalMember(VarName, OwnerClass);
        Node->NodePosX = PosX;
        Node->NodePosY = PosY;
        Graph->AddNode(Node, true, false);
        Node->CreateNewGuid();
        Node->PostPlacedNewNode();
        Node->AllocateDefaultPins();
        return Node;
    }

    UK2Node_VariableSet* CreateVariableSet(UEdGraph* Graph, UClass* OwnerClass, FName VarName, int32 PosX, int32 PosY)
    {
        UK2Node_VariableSet* Node = NewObject<UK2Node_VariableSet>(Graph);
        Node->VariableReference.SetExternalMember(VarName, OwnerClass);
        Node->NodePosX = PosX;
        Node->NodePosY = PosY;
        Graph->AddNode(Node, true, false);
        Node->CreateNewGuid();
        Node->PostPlacedNewNode();
        Node->AllocateDefaultPins();
        return Node;
    }

    bool Connect(UEdGraphPin* A, UEdGraphPin* B, const TCHAR* Label)
    {
        if (!A || !B)
        {
            UE_LOG(LogTemp, Warning, TEXT("AutoCombat: Connect(%s) failed — %s"), Label, !A ? (!B ? TEXT("A and B null") : TEXT("A null")) : TEXT("B null"));
            return false;
        }
        A->MakeLinkTo(B);
        return true;
    }
}

TSharedPtr<FJsonObject> FAutoCombat::SetupDistanceDamage(const TSharedPtr<FJsonObject>& Params)
{
    TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();

    if (!Params.IsValid())
    {
        Result->SetBoolField(TEXT("success"), false);
        Result->SetStringField(TEXT("error"), TEXT("Missing params"));
        return Result;
    }

    // Parse
    FString BlueprintName;
    FString TargetClassName;
    FString TargetHpVar;
    double DamagePerSec = 50.0;
    double RangeUU = 250.0;
    FString DefeatMsg = TEXT("Target defeated!");

    if (!Params->TryGetStringField(TEXT("blueprint_name"), BlueprintName) ||
        !Params->TryGetStringField(TEXT("target_class_name"), TargetClassName) ||
        !Params->TryGetStringField(TEXT("target_hp_variable"), TargetHpVar))
    {
        Result->SetBoolField(TEXT("success"), false);
        Result->SetStringField(TEXT("error"), TEXT("Missing blueprint_name, target_class_name, or target_hp_variable"));
        return Result;
    }
    Params->TryGetNumberField(TEXT("damage_per_second"), DamagePerSec);
    Params->TryGetNumberField(TEXT("range_uu"), RangeUU);
    Params->TryGetStringField(TEXT("defeat_message"), DefeatMsg);

    UBlueprint* Blueprint = LoadBlueprintByName(BlueprintName);
    if (!Blueprint)
    {
        Result->SetBoolField(TEXT("success"), false);
        Result->SetStringField(TEXT("error"), FString::Printf(TEXT("Blueprint not found: %s"), *BlueprintName));
        return Result;
    }

    UClass* TargetClass = ResolveTargetClass(TargetClassName);
    if (!TargetClass)
    {
        Result->SetBoolField(TEXT("success"), false);
        Result->SetStringField(TEXT("error"), FString::Printf(TEXT("Target class not found: %s"), *TargetClassName));
        return Result;
    }

    FProperty* HpProp = TargetClass->FindPropertyByName(FName(*TargetHpVar));
    if (!HpProp)
    {
        Result->SetBoolField(TEXT("success"), false);
        Result->SetStringField(TEXT("error"), FString::Printf(TEXT("Variable '%s' not found on %s"), *TargetHpVar, *TargetClassName));
        return Result;
    }

    if (Blueprint->UbergraphPages.Num() == 0)
    {
        Result->SetBoolField(TEXT("success"), false);
        Result->SetStringField(TEXT("error"), TEXT("Blueprint has no event graph"));
        return Result;
    }
    UEdGraph* Graph = Blueprint->UbergraphPages[0];

    // Idempotent: nuke previously-added combat nodes in Y >= 1000 zone
    PurgeCombatNodes(Graph);

    const int32 BaseX = 0;
    const int32 BaseY = COMBAT_GRAPH_Y_BASE;
    const int32 Step = 350;

    // ----- Create nodes -----
    UK2Node_Event* Tick = CreateTickEvent(Graph, BaseX, BaseY);
    UK2Node_CallFunction* GetActor = CreateCallFunction(
        Graph, UGameplayStatics::StaticClass(),
        GET_FUNCTION_NAME_CHECKED(UGameplayStatics, GetActorOfClass),
        BaseX + Step, BaseY);
    if (!GetActor)
    {
        Result->SetBoolField(TEXT("success"), false);
        Result->SetStringField(TEXT("error"), TEXT("Failed to create GetActorOfClass node"));
        return Result;
    }
    // Set default class object on ActorClass pin
    if (UEdGraphPin* ActorClassPin = GetActor->FindPin(TEXT("ActorClass")))
    {
        ActorClassPin->DefaultObject = TargetClass;
    }

    UK2Node_DynamicCast* CastNode = CreateDynamicCast(Graph, TargetClass, BaseX + Step * 2, BaseY);

    UK2Node_CallFunction* Distance = CreateCallFunction(
        Graph, AActor::StaticClass(),
        GET_FUNCTION_NAME_CHECKED(AActor, GetDistanceTo),
        BaseX + Step * 3, BaseY);
    if (!Distance)
    {
        Result->SetBoolField(TEXT("success"), false);
        Result->SetStringField(TEXT("error"), TEXT("Failed to create GetDistanceTo node"));
        return Result;
    }

    // Less comparison (float < range)
    UK2Node_CallFunction* CompareLess = CreateCallFunction(
        Graph, UKismetMathLibrary::StaticClass(),
        FName(TEXT("Less_DoubleDouble")), BaseX + Step * 4, BaseY);
    if (!CompareLess)
    {
        CompareLess = CreateCallFunction(Graph, UKismetMathLibrary::StaticClass(),
            FName(TEXT("Less_FloatFloat")), BaseX + Step * 4, BaseY);
    }
    if (!CompareLess)
    {
        Result->SetBoolField(TEXT("success"), false);
        Result->SetStringField(TEXT("error"), TEXT("Failed to create Less_Double node"));
        return Result;
    }

    UK2Node_IfThenElse* Branch = CreateBranch(Graph, BaseX + Step * 5, BaseY);

    UK2Node_VariableGet* GetHp = CreateVariableGet(Graph, TargetClass, FName(*TargetHpVar), BaseX + Step * 6, BaseY - 150);

    UK2Node_CallFunction* Mul = CreateCallFunction(Graph, UKismetMathLibrary::StaticClass(),
        FName(TEXT("Multiply_DoubleDouble")), BaseX + Step * 6, BaseY + 80);
    if (!Mul)
    {
        Mul = CreateCallFunction(Graph, UKismetMathLibrary::StaticClass(),
            FName(TEXT("Multiply_FloatFloat")), BaseX + Step * 6, BaseY + 80);
    }

    UK2Node_CallFunction* Sub = CreateCallFunction(Graph, UKismetMathLibrary::StaticClass(),
        FName(TEXT("Subtract_DoubleDouble")), BaseX + Step * 7, BaseY);
    if (!Sub)
    {
        Sub = CreateCallFunction(Graph, UKismetMathLibrary::StaticClass(),
            FName(TEXT("Subtract_FloatFloat")), BaseX + Step * 7, BaseY);
    }

    UK2Node_VariableSet* SetHp = CreateVariableSet(Graph, TargetClass, FName(*TargetHpVar), BaseX + Step * 8, BaseY);

    UK2Node_CallFunction* LeqZero = CreateCallFunction(Graph, UKismetMathLibrary::StaticClass(),
        FName(TEXT("LessEqual_DoubleDouble")), BaseX + Step * 9, BaseY + 150);
    if (!LeqZero)
    {
        LeqZero = CreateCallFunction(Graph, UKismetMathLibrary::StaticClass(),
            FName(TEXT("LessEqual_FloatFloat")), BaseX + Step * 9, BaseY + 150);
    }

    UK2Node_IfThenElse* DeathBranch = CreateBranch(Graph, BaseX + Step * 10, BaseY);

    UK2Node_CallFunction* Destroy = CreateCallFunction(Graph, AActor::StaticClass(),
        GET_FUNCTION_NAME_CHECKED(AActor, K2_DestroyActor), BaseX + Step * 11, BaseY);
    if (!Destroy)
    {
        Result->SetBoolField(TEXT("success"), false);
        Result->SetStringField(TEXT("error"), TEXT("Failed to create DestroyActor node"));
        return Result;
    }

    UK2Node_CallFunction* PrintWin = CreateCallFunction(Graph, UKismetSystemLibrary::StaticClass(),
        GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, PrintString), BaseX + Step * 12, BaseY);
    if (UEdGraphPin* InStringPin = PrintWin->FindPin(TEXT("InString")))
    {
        InStringPin->DefaultValue = DefeatMsg;
    }

    // ----- Lookup pins -----
    const FName PN_Exec = UEdGraphSchema_K2::PN_Execute; // "execute"
    const FName PN_Then = UEdGraphSchema_K2::PN_Then;    // "then"
    const FName PN_Self = UEdGraphSchema_K2::PN_Self;    // "self"
    const FName PN_Condition = UEdGraphSchema_K2::PN_Condition; // "Condition"
    const FName PN_CastInput = UEdGraphSchema_K2::PN_ObjectToCast; // "Object"
    const FName PN_CastSucceeded = UEdGraphSchema_K2::PN_CastSucceeded;
    const FName PN_ReturnValue = UEdGraphSchema_K2::PN_ReturnValue; // "ReturnValue"

    UEdGraphPin* TickExec = FindPin(Tick, PN_Then, EGPD_Output);
    UEdGraphPin* TickDelta = FindPin(Tick, FName(TEXT("DeltaSeconds")), EGPD_Output);

    UEdGraphPin* GetActorExecIn = FindPin(GetActor, PN_Exec, EGPD_Input);
    UEdGraphPin* GetActorExecOut = FindPin(GetActor, PN_Then, EGPD_Output);
    UEdGraphPin* GetActorReturn = FindPin(GetActor, PN_ReturnValue, EGPD_Output);

    UEdGraphPin* CastExecIn = FindPin(CastNode, PN_Exec, EGPD_Input);
    UEdGraphPin* CastSucceededExec = FindPin(CastNode, PN_CastSucceeded, EGPD_Output);
    UEdGraphPin* CastObjectIn = FindPin(CastNode, PN_CastInput, EGPD_Input);
    // The typed output pin: As<ClassName>
    FName CastOutPinName = *FString::Printf(TEXT("As%s"), *TargetClass->GetName().Replace(TEXT("_C"), TEXT("")));
    UEdGraphPin* CastTypedOut = FindPin(CastNode, CastOutPinName, EGPD_Output);
    if (!CastTypedOut)
    {
        // Fallback: first output pin that's an Object and not exec
        for (UEdGraphPin* Pin : CastNode->Pins)
        {
            if (Pin && Pin->Direction == EGPD_Output && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Object)
            {
                CastTypedOut = Pin;
                break;
            }
        }
    }

    UEdGraphPin* DistExecIn = FindPin(Distance, PN_Exec, EGPD_Input);
    UEdGraphPin* DistExecOut = FindPin(Distance, PN_Then, EGPD_Output);
    UEdGraphPin* DistOther = FindPin(Distance, FName(TEXT("OtherActor")), EGPD_Input);
    UEdGraphPin* DistReturn = FindPin(Distance, PN_ReturnValue, EGPD_Output);

    UEdGraphPin* CmpA = nullptr;
    UEdGraphPin* CmpB = nullptr;
    UEdGraphPin* CmpOut = nullptr;
    for (UEdGraphPin* Pin : CompareLess->Pins)
    {
        if (!Pin) continue;
        if (Pin->Direction == EGPD_Input && Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec)
        {
            if (!CmpA) CmpA = Pin; else if (!CmpB) CmpB = Pin;
        }
        else if (Pin->Direction == EGPD_Output && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Boolean)
        {
            CmpOut = Pin;
        }
    }
    if (CmpB)
    {
        CmpB->DefaultValue = FString::Printf(TEXT("%f"), RangeUU);
    }

    UEdGraphPin* BranchExecIn = FindPin(Branch, PN_Exec, EGPD_Input);
    UEdGraphPin* BranchCondition = FindPin(Branch, PN_Condition, EGPD_Input);
    UEdGraphPin* BranchThen = FindPin(Branch, PN_Then, EGPD_Output);

    UEdGraphPin* GetHpSelf = FindPin(GetHp, PN_Self, EGPD_Input);
    UEdGraphPin* GetHpOut = nullptr;
    for (UEdGraphPin* Pin : GetHp->Pins)
    {
        if (Pin && Pin->Direction == EGPD_Output && Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec && Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Object)
        {
            GetHpOut = Pin;
            break;
        }
    }

    UEdGraphPin* MulA = nullptr;
    UEdGraphPin* MulB = nullptr;
    UEdGraphPin* MulOut = nullptr;
    if (Mul)
    {
        for (UEdGraphPin* Pin : Mul->Pins)
        {
            if (Pin->Direction == EGPD_Input && Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec)
            {
                if (!MulA) MulA = Pin; else if (!MulB) MulB = Pin;
            }
            else if (Pin->Direction == EGPD_Output && Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec)
            {
                MulOut = Pin;
            }
        }
        if (MulA)
        {
            MulA->DefaultValue = FString::Printf(TEXT("%f"), DamagePerSec);
        }
    }

    UEdGraphPin* SubA = nullptr;
    UEdGraphPin* SubB = nullptr;
    UEdGraphPin* SubOut = nullptr;
    if (Sub)
    {
        for (UEdGraphPin* Pin : Sub->Pins)
        {
            if (Pin->Direction == EGPD_Input && Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec)
            {
                if (!SubA) SubA = Pin; else if (!SubB) SubB = Pin;
            }
            else if (Pin->Direction == EGPD_Output && Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec)
            {
                SubOut = Pin;
            }
        }
    }

    UEdGraphPin* SetHpExecIn = FindPin(SetHp, PN_Exec, EGPD_Input);
    UEdGraphPin* SetHpExecOut = FindPin(SetHp, PN_Then, EGPD_Output);
    UEdGraphPin* SetHpSelf = FindPin(SetHp, PN_Self, EGPD_Input);
    UEdGraphPin* SetHpValueIn = FindPin(SetHp, FName(*TargetHpVar), EGPD_Input);
    if (!SetHpValueIn)
    {
        for (UEdGraphPin* Pin : SetHp->Pins)
        {
            if (Pin && Pin->Direction == EGPD_Input && Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec && Pin->PinName != PN_Self)
            {
                SetHpValueIn = Pin;
                break;
            }
        }
    }

    UEdGraphPin* LeqA = nullptr;
    UEdGraphPin* LeqB = nullptr;
    UEdGraphPin* LeqOut = nullptr;
    if (LeqZero)
    {
        for (UEdGraphPin* Pin : LeqZero->Pins)
        {
            if (Pin->Direction == EGPD_Input && Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec)
            {
                if (!LeqA) LeqA = Pin; else if (!LeqB) LeqB = Pin;
            }
            else if (Pin->Direction == EGPD_Output && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Boolean)
            {
                LeqOut = Pin;
            }
        }
        if (LeqB)
        {
            LeqB->DefaultValue = TEXT("0");
        }
    }

    UEdGraphPin* DeathExecIn = FindPin(DeathBranch, PN_Exec, EGPD_Input);
    UEdGraphPin* DeathCondition = FindPin(DeathBranch, PN_Condition, EGPD_Input);
    UEdGraphPin* DeathThen = FindPin(DeathBranch, PN_Then, EGPD_Output);

    UEdGraphPin* DestroyExecIn = FindPin(Destroy, PN_Exec, EGPD_Input);
    UEdGraphPin* DestroyExecOut = FindPin(Destroy, PN_Then, EGPD_Output);
    UEdGraphPin* DestroySelf = FindPin(Destroy, PN_Self, EGPD_Input);

    UEdGraphPin* PrintExecIn = FindPin(PrintWin, PN_Exec, EGPD_Input);

    // ----- Connect -----
    Connect(TickExec, GetActorExecIn, TEXT("Tick→GetActor.exec"));
    Connect(GetActorExecOut, CastExecIn, TEXT("GetActor.then→Cast.exec"));
    Connect(GetActorReturn, CastObjectIn, TEXT("GetActor.return→Cast.Object"));

    Connect(CastSucceededExec, DistExecIn, TEXT("Cast.success→Dist.exec"));
    Connect(CastTypedOut, DistOther, TEXT("Cast.As→Dist.OtherActor"));
    // Distance's self pin is implicit (the calling pawn itself)

    Connect(DistReturn, CmpA, TEXT("Dist→Cmp.A"));

    Connect(DistExecOut, BranchExecIn, TEXT("Dist.then→Branch.exec"));
    Connect(CmpOut, BranchCondition, TEXT("Cmp→Branch.cond"));

    Connect(BranchThen, SetHpExecIn, TEXT("Branch.true→SetHp.exec"));
    Connect(CastTypedOut, GetHpSelf, TEXT("Cast.As→GetHp.self"));
    Connect(CastTypedOut, SetHpSelf, TEXT("Cast.As→SetHp.self"));
    Connect(GetHpOut, SubA, TEXT("GetHp→Sub.A"));
    Connect(TickDelta, MulB, TEXT("Tick.dt→Mul.B"));
    Connect(MulOut, SubB, TEXT("Mul→Sub.B"));
    Connect(SubOut, SetHpValueIn, TEXT("Sub→SetHp.value"));

    Connect(SetHpExecOut, DeathExecIn, TEXT("SetHp.then→DeathBranch.exec"));
    Connect(SubOut, LeqA, TEXT("Sub→Leq.A"));
    Connect(LeqOut, DeathCondition, TEXT("Leq→DeathBranch.cond"));

    Connect(DeathThen, DestroyExecIn, TEXT("DeathBranch.true→Destroy.exec"));
    Connect(CastTypedOut, DestroySelf, TEXT("Cast.As→Destroy.self"));
    Connect(DestroyExecOut, PrintExecIn, TEXT("Destroy.then→Print.exec"));

    Blueprint->MarkPackageDirty();
    FKismetEditorUtilities::CompileBlueprint(Blueprint);

    Result->SetBoolField(TEXT("success"), true);
    Result->SetStringField(TEXT("blueprint"), BlueprintName);
    Result->SetStringField(TEXT("target_class"), TargetClass->GetName());
    Result->SetNumberField(TEXT("range"), RangeUU);
    Result->SetNumberField(TEXT("damage_per_second"), DamagePerSec);
    return Result;
}
