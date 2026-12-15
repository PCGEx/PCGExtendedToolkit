// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Core/PCGExIsolineSampling.h"

#include "PCGCommon.h"
#include "PCGElement.h"
#include "PCGPoint.h"
#include "Core/PCGExContext.h"
#include "Core/PCGExMTCommon.h"
#include "Data/PCGBasePointData.h"
#include "Data/PCGExData.h"
#include "Data/PCGExDataHelpers.h"
#include "Data/PCGExDataTags.h"
#include "Data/PCGExPointIO.h"
#include "Data/PCGPointArrayData.h"
#include "Data/PCGSpatialData.h"
#include "Data/PCGSurfaceData.h"
#include "Helpers/PCGExPointArrayDataHelpers.h"
#include "Helpers/PCGHelpers.h"
#include "Math/RotationMatrix.h"
#include "Metadata/PCGMetadata.h"
#include "Paths/PCGExPathsHelpers.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#define LOCTEXT_NAMESPACE "PCGExIsolineSampling"

namespace PCGExIsolineSampling
{
	using namespace PCGExIsolines;

	/** Nodes projected per block: also bounds how far a block's scratch metadata grows. */
	constexpr int32 SampledNodesPerBlock = 4096;

	/** Candidate cells are scanned for ownership before the lattice is sized, so they get their own, looser cap. */
	constexpr double MaxCandidateCells = static_cast<double>(MaxLatticeNodes) * 4;

	/** World lattice indices stay well inside int32. */
	constexpr double MaxWorldIndex = 1000000000.0;

	/** Elevations within this distance of zero are stored unbiased; past it, the bias is a multiple of it. */
	constexpr double ElevationBiasQuantum = 1000000.0;

	/** A surface whose up axis is closer to world up than this projects straight down: its nodes keep their lattice XY. */
	constexpr double UpTolerance = 1e-12;

	/** A gradient shorter than this, per cm, has no direction: Uphill is zero there. */
	constexpr double FlatGradient = 1e-12;

	/** A node that fails to project next to one that did is projected again from this fraction of a lattice step off its
	 *  position: UPCGLandscapeData::ProjectPoint rejects the vertices on a landscape's +X and +Y edges. */
	constexpr double RimPull = 1e-6;

	/** Where to pull from, tried in this order. The order is fixed so every job samples a rim node the same way. */
	constexpr int32 RimDirections[8][2] = {{-1, 0}, {0, -1}, {-1, -1}, {1, 0}, {0, 1}, {1, 1}, {-1, 1}, {1, -1}};

	void LogLatticeTooLarge(FPCGExContext* InContext)
	{
		PCGE_LOG_C(Error, GraphAndLog, InContext, LOCTEXT("LatticeTooLarge", "The lattice would need too many nodes for this area: raise Resolution."));
	}

	/** Nodes of a lattice row to project: those a contoured cell touches, and InHalo more around them. Inclusive range,
	 *  none when OutFirst > OutLast. */
	void GetSampledNodes(const FLattice& InLattice, const int32 InRow, const int32 InHalo, int32& OutFirst, int32& OutLast)
	{
		OutFirst = MAX_int32;
		OutLast = -1;
		for (int32 Row = FMath::Max(0, InRow - InHalo); Row <= FMath::Min(InLattice.NumV - 1, InRow + InHalo); Row++)
		{
			int32 First = 0;
			int32 Last = -1;
			InLattice.GetContouredNodes(Row, First, Last);
			if (First <= Last)
			{
				OutFirst = FMath::Min(OutFirst, First - InHalo);
				OutLast = FMath::Max(OutLast, Last + InHalo);
			}
		}

		OutFirst = FMath::Max(OutFirst, 0);
		OutLast = FMath::Min(OutLast, InLattice.NumU - 1);
	}

	/** Whether any of the eight nodes around lattice node (InI, InJ) holds a sample. */
	bool HasSampledNeighbor(const FLattice& InLattice, const int32 InI, const int32 InJ)
	{
		for (int32 J = FMath::Max(0, InJ - 1); J <= FMath::Min(InLattice.NumV - 1, InJ + 1); J++)
		{
			for (int32 I = FMath::Max(0, InI - 1); I <= FMath::Min(InLattice.NumU - 1, InI + 1); I++)
			{
				if (InLattice.Valid[InLattice.GetNode(I, J)])
				{
					return true;
				}
			}
		}

		return false;
	}

	/** A vertex on a lattice edge has at most one coordinate with a fraction: the way along that edge, from OutNodeA to
	 *  OutNodeB. The two are the same node when the vertex sits on one. Not for a cut point, which is off the edges. */
	void GetVertexEdge(const FLattice& InLattice, const FVector2D& InVertex, int32& OutNodeA, int32& OutNodeB, double& OutAlpha)
	{
		const double LocalU = InVertex.X - InLattice.Origin.X;
		const double LocalV = InVertex.Y - InLattice.Origin.Y;
		const int32 I = FMath::Clamp(FMath::FloorToInt32(LocalU), 0, InLattice.NumU - 1);
		const int32 J = FMath::Clamp(FMath::FloorToInt32(LocalV), 0, InLattice.NumV - 1);
		const double AlongU = LocalU - I;
		const double AlongV = LocalV - J;

		OutNodeA = InLattice.GetNode(I, J);
		OutNodeB = OutNodeA;
		OutAlpha = AlongU > 0 ? AlongU : AlongV;

		if (AlongU > 0 && I + 1 < InLattice.NumU)
		{
			OutNodeB = OutNodeA + 1;
		}
		else if (AlongV > 0 && J + 1 < InLattice.NumV)
		{
			OutNodeB = OutNodeA + InLattice.NumU;
		}
	}

	/** Writes one value on InNum points from InOffset on. A null writer writes nothing. */
	template <typename T>
	void FillValue(const TSharedPtr<PCGExData::TBuffer<T>>& InWriter, const int32 InOffset, const int32 InNum, const T& InValue)
	{
		if (!InWriter)
		{
			return;
		}

		PCGExData::TBuffer<T>& Writer = *InWriter;
		for (int32 i = 0; i < InNum; i++)
		{
			Writer.SetValue(InOffset + i, InValue);
		}
	}

	/** The part [OutStart, OutEnd] of the segment from InA to InB, as fractions, that InBox holds, border included. False for
	 *  none. */
	bool ClipSegmentToBox(const FBox2D& InBox, const FVector2D& InA, const FVector2D& InB, double& OutStart, double& OutEnd)
	{
		OutStart = 0;
		OutEnd = 1;

		const auto ClipAxis = [&](const double InFrom, const double InTo, const double InMin, const double InMax)
		{
			const double Delta = InTo - InFrom;
			if (Delta == 0)
			{
				return InFrom >= InMin && InFrom <= InMax;
			}

			double Enter = (InMin - InFrom) / Delta;
			double Leave = (InMax - InFrom) / Delta;
			if (Enter > Leave)
			{
				Swap(Enter, Leave);
			}

			OutStart = FMath::Max(OutStart, Enter);
			OutEnd = FMath::Min(OutEnd, Leave);
			return OutStart <= OutEnd;
		};

		return ClipAxis(InA.X, InB.X, InBox.Min.X, InBox.Max.X) && ClipAxis(InA.Y, InB.Y, InBox.Min.Y, InBox.Max.Y);
	}

	/** What is kept of the segment from vertex InA to the next vertex InB: the part [OutStart, OutEnd] of it, as fractions.
	 *  False for nothing. */
	using FKeepSegment = TFunctionRef<bool(int32 InA, int32 InB, double& OutStart, double& OutEnd)>;

	/** Rebuilds the lines from the kept parts of their segments. A line of InWholeLines stays as it is; any other comes out
	 *  as its runs of kept parts, each an open line, unless nothing of a closed line was cut. */
	void ClipLines(FContours& InOutContours, TArray<FVector>& InOutPositions, const TConstArrayView<int8> InWholeLines, FKeepSegment InKeep)
	{
		const TArray<FVector2D>& Vertices = InOutContours.Vertices;

		FContours Result;
		TArray<FVector> ResultPositions;
		Result.Lines.Reserve(InOutContours.Lines.Num());
		Result.Vertices.Reserve(Vertices.Num());
		ResultPositions.Reserve(InOutPositions.Num());

		const auto Emit = [&](const int32 InLevel, const TConstArrayView<FVector2D> InVertices, const TConstArrayView<FVector> InPositions, const bool bInClosed)
		{
			FLine& Line = Result.Lines.Emplace_GetRef();
			Line.Level = InLevel;
			Line.FirstVertex = Result.Vertices.Num();
			Line.NumVertices = InVertices.Num();
			Line.bClosed = bInClosed;
			Result.Vertices.Append(InVertices);
			ResultPositions.Append(InPositions);
		};

		// The runs of the line being cut, as [X, Y) ranges of the two arrays.
		TArray<FVector2D> RunVertices;
		TArray<FVector> RunPositions;
		TArray<FIntPoint> Runs;

		const auto AddPoint = [&](const int32 InA, const int32 InB, const double InAlpha)
		{
			if (InAlpha <= 0)
			{
				RunVertices.Add(Vertices[InA]);
				RunPositions.Add(InOutPositions[InA]);
			}
			else if (InAlpha >= 1)
			{
				RunVertices.Add(Vertices[InB]);
				RunPositions.Add(InOutPositions[InB]);
			}
			else
			{
				RunVertices.Add(FMath::Lerp(Vertices[InA], Vertices[InB], InAlpha));
				RunPositions.Add(FMath::Lerp(InOutPositions[InA], InOutPositions[InB], InAlpha));
			}
		};

		const auto EmitRun = [&](const int32 InLevel, const FIntPoint& InRun, const bool bInClosed)
		{
			Emit(InLevel, MakeArrayView(RunVertices.GetData() + InRun.X, InRun.Y - InRun.X), MakeArrayView(RunPositions.GetData() + InRun.X, InRun.Y - InRun.X), bInClosed);
		};

		for (int32 LineIndex = 0; LineIndex < InOutContours.Lines.Num(); LineIndex++)
		{
			const FLine Line = InOutContours.Lines[LineIndex];
			if (InWholeLines[LineIndex])
			{
				Emit(Line.Level, InOutContours.GetVertices(Line), MakeArrayView(InOutPositions.GetData() + Line.FirstVertex, Line.NumVertices), Line.bClosed);
				continue;
			}

			RunVertices.Reset();
			RunPositions.Reset();
			Runs.Reset();

			const int32 NumSegments = Line.bClosed ? Line.NumVertices : Line.NumVertices - 1;
			int32 RunStart = INDEX_NONE;
			bool bStartsOnFirstVertex = false;

			const auto EndRun = [&]()
			{
				if (RunStart != INDEX_NONE)
				{
					Runs.Add(FIntPoint(RunStart, RunVertices.Num()));
					RunStart = INDEX_NONE;
				}
			};

			for (int32 Segment = 0; Segment < NumSegments; Segment++)
			{
				const int32 A = Line.FirstVertex + Segment;
				const int32 B = Line.FirstVertex + (Segment + 1) % Line.NumVertices;

				double Start = 0;
				double End = 1;
				if (!InKeep(A, B, Start, End) || !(End > Start))
				{
					EndRun();
					continue;
				}

				if (RunStart == INDEX_NONE || Start > 0)
				{
					EndRun();
					RunStart = RunVertices.Num();
					AddPoint(A, B, Start);
					bStartsOnFirstVertex |= Segment == 0 && Start <= 0;
				}

				AddPoint(A, B, End);
				if (End < 1)
				{
					EndRun();
				}
			}

			// Still running after a closed line's last segment: the run is back on the first vertex.
			const bool bEndsOnFirstVertex = Line.bClosed && RunStart != INDEX_NONE;
			EndRun();

			if (Runs.IsEmpty())
			{
				continue;
			}

			if (!bEndsOnFirstVertex || !bStartsOnFirstVertex)
			{
				for (const FIntPoint& Run : Runs)
				{
					EmitRun(Line.Level, Run, false);
				}

				continue;
			}

			if (Runs.Num() == 1)
			{
				// Nothing was cut: the loop, its first vertex repeated at the end.
				EmitRun(Line.Level, FIntPoint(Runs[0].X, Runs[0].Y - 1), true);
				continue;
			}

			// The last run carries on into the first one, through the vertex they share.
			const FIntPoint FirstRun = Runs[0];
			const FIntPoint LastRun = Runs.Last();
			EmitRun(Line.Level, LastRun, false);
			Result.Lines.Last().NumVertices += FirstRun.Y - FirstRun.X - 1;
			Result.Vertices.Append(RunVertices.GetData() + FirstRun.X + 1, FirstRun.Y - FirstRun.X - 1);
			ResultPositions.Append(RunPositions.GetData() + FirstRun.X + 1, FirstRun.Y - FirstRun.X - 1);

			for (int32 Run = 1; Run + 1 < Runs.Num(); Run++)
			{
				EmitRun(Line.Level, Runs[Run], false);
			}
		}

		InOutContours = MoveTemp(Result);
		InOutPositions = MoveTemp(ResultPositions);
	}
}

namespace PCGExIsolines
{
	/** One job's samples. The lattice's origin is the world lattice index of its node (0, 0). */
	struct FSurfaceLattice
	{
		FLattice Values;

		/** Attribute source only: world Z per node, less the elevation bias. */
		TArray<FValue> Heights;

		/** Tilted surfaces only: the projected node. */
		TArray<FVector> Positions;
	};

	/** A line that passed the filters, with the values it carries. Its line index is its index among the output lines. */
	struct FOutputLine
	{
		/** Index into the contours' lines. */
		int32 Line = 0;

		/** First point of the line in a Merged output. */
		int32 Offset = 0;

		double Level = 0;
		int32 LevelIndex = 0;
		bool bMajor = false;

		/** 1 when the line closes around higher values, -1 around lower ones, 0 for an open line. */
		int32 Enclosure = 0;
	};

	/** Point attribute writers of one output; a null one is not written. */
	struct FPointWriters
	{
		TSharedPtr<PCGExData::TBuffer<double>> Level;
		TSharedPtr<PCGExData::TBuffer<int32>> LevelIndex;
		TSharedPtr<PCGExData::TBuffer<int32>> LineIndex;
		TSharedPtr<PCGExData::TBuffer<bool>> Major;
		TSharedPtr<PCGExData::TBuffer<int32>> Enclosure;
		TSharedPtr<PCGExData::TBuffer<double>> Steepness;
		TSharedPtr<PCGExData::TBuffer<FVector>> Uphill;
		TSharedPtr<PCGExData::TBuffer<FVector>> Normal;

		// TODO: a name Boot accepts can still fail to make a writer (reserved names); the value is then dropped without a warning.
		void Init(const TSharedRef<PCGExData::FFacade>& InFacade, const FConfig& InConfig, const bool bInLineValues)
		{
			const PCGExData::EBufferInit BufferInit = PCGExData::EBufferInit::New;

			if (bInLineValues)
			{
				if (InConfig.bWriteLevel) { Level = InFacade->GetWritable<double>(FPCGAttributeIdentifier(InConfig.LevelAttributeName), 0.0, true, BufferInit); }
				if (InConfig.bWriteLevelIndex) { LevelIndex = InFacade->GetWritable<int32>(FPCGAttributeIdentifier(InConfig.LevelIndexAttributeName), 0, false, BufferInit); }
				if (InConfig.bWriteLineIndex) { LineIndex = InFacade->GetWritable<int32>(FPCGAttributeIdentifier(InConfig.LineIndexAttributeName), 0, false, BufferInit); }
				if (InConfig.bMarkMajor) { Major = InFacade->GetWritable<bool>(FPCGAttributeIdentifier(InConfig.MajorAttributeName), false, false, BufferInit); }
				if (InConfig.bWriteEnclosure) { Enclosure = InFacade->GetWritable<int32>(FPCGAttributeIdentifier(InConfig.EnclosureAttributeName), 0, false, BufferInit); }
			}

			if (InConfig.bWriteSteepness) { Steepness = InFacade->GetWritable<double>(FPCGAttributeIdentifier(InConfig.SteepnessAttributeName), 0.0, true, BufferInit); }
			if (InConfig.bWriteUphill) { Uphill = InFacade->GetWritable<FVector>(FPCGAttributeIdentifier(InConfig.UphillAttributeName), FVector::ZeroVector, true, BufferInit); }
			if (InConfig.bWriteNormal) { Normal = InFacade->GetWritable<FVector>(FPCGAttributeIdentifier(InConfig.NormalAttributeName), FVector::UpVector, true, BufferInit); }
		}
	};

#pragma region FSurfaceJob

	void FSurfaceJob::InitializeOutputData(const TSharedPtr<PCGExData::FPointIO>& InOutput) const
	{
		check(Config && Surface && InOutput);

		FPCGInitializeFromDataParams Params(Surface);
		Params.bInheritMetadata = Config->bOutputSurfaceAttributes;
		InOutput->GetOut()->InitializeFromDataWithParams(Params);
	}

	int32 FSurfaceJob::GetHalo() const
	{
		return Config->NeedsSurfaceFrame() ? 1 : 0;
	}

	FVector2D FSurfaceJob::GetNodePosition(const int32 InI, const int32 InJ) const
	{
		return Frame.Origin + Frame.AxisU * (Frame.Step.X * InI) + Frame.AxisV * (Frame.Step.Y * InJ);
	}

	bool FSurfaceJob::TakesCell(const int32 InI, const int32 InJ) const
	{
		if (!Config->bCutAtDomain)
		{
			const FVector2D Position = GetNodePosition(InI, InJ);
			return Position.X >= DomainXY.Min.X && Position.X < DomainXY.Max.X && Position.Y >= DomainXY.Min.Y && Position.Y < DomainXY.Max.Y;
		}

		// Every cell whose box overlaps the domain's: at worst a few more than the domain touches, and the cut drops
		// what they draw outside it. A cell that only shares a border with the domain is left to the next domain.
		FBox2D Cell(EForceInit::ForceInit);
		Cell += GetNodePosition(InI, InJ);
		Cell += GetNodePosition(InI + 1, InJ);
		Cell += GetNodePosition(InI, InJ + 1);
		Cell += GetNodePosition(InI + 1, InJ + 1);
		return Cell.Max.X > DomainXY.Min.X && Cell.Min.X < DomainXY.Max.X && Cell.Max.Y > DomainXY.Min.Y && Cell.Min.Y < DomainXY.Max.Y;
	}

	bool FSurfaceJob::Prepare(FPCGExContext* InContext, const FBox& InDomain)
	{
		if (!Config || !Surface || !InDomain.IsValid)
		{
			bPrepared = false;
			return false;
		}

		// The frame of a tilted landscape is taken back through the pre-projection, which Prepare sets up again below.
		PCGExDensitySampling::FPreProjection FramePreProjection;
		FramePreProjection.Init(InDomain, Surface->GetTransform());
		return Prepare(InContext, InDomain, PCGExSurfaceSampling::MakeLatticeFrame(InContext, Surface, FramePreProjection, Config->Resolution, Config->bAlignToLandscapeVertices));
	}

	bool FSurfaceJob::Prepare(FPCGExContext* InContext, const FBox& InDomain, const PCGExSurfaceSampling::FLatticeFrame& InFrame)
	{
		using namespace PCGExIsolineSampling;

		bPrepared = false;
		bDomainHoldsNoNode = false;
		Domain = InDomain;

		if (!Config || !Surface || !Domain.IsValid || Domain.Max.X <= Domain.Min.X || Domain.Max.Y <= Domain.Min.Y
			|| !(InFrame.Step.X > 0 && InFrame.Step.Y > 0))
		{
			return false;
		}

		const FTransform SurfaceTransform = Surface->GetTransform();
		PreProjection.Init(Domain, SurfaceTransform);
		Frame = InFrame;
		DomainXY = FBox2D(FVector2D(Domain.Min), FVector2D(Domain.Max));

		bKeepNodePositions = PreProjection.bNeedsLocalTransformation && !FMath::IsNearlyEqual(SurfaceTransform.GetRotation().GetUpVector().Z, 1.0, UpTolerance);

		const FBox ElevationBounds = Surface->IsBounded() ? Surface->GetBounds() : Domain;
		const double MidElevation = ElevationBounds.IsValid ? (ElevationBounds.Min.Z + ElevationBounds.Max.Z) * 0.5 : 0;
		ElevationBias = FMath::IsFinite(MidElevation) && FMath::Abs(MidElevation) > ElevationBiasQuantum ? FMath::RoundToDouble(MidElevation / ElevationBiasQuantum) * ElevationBiasQuantum : 0;

		const FVector2D Corners[4] = {DomainXY.Min, FVector2D(DomainXY.Max.X, DomainXY.Min.Y), FVector2D(DomainXY.Min.X, DomainXY.Max.Y), DomainXY.Max};

		double MinU = MAX_dbl;
		double MaxU = -MAX_dbl;
		double MinV = MAX_dbl;
		double MaxV = -MAX_dbl;
		for (const FVector2D& Corner : Corners)
		{
			const FVector2D Delta = Corner - Frame.Origin;
			const double U = FVector2D::DotProduct(Delta, Frame.AxisU) / Frame.Step.X;
			const double V = FVector2D::DotProduct(Delta, Frame.AxisV) / Frame.Step.Y;
			MinU = FMath::Min(MinU, U);
			MaxU = FMath::Max(MaxU, U);
			MinV = FMath::Min(MinV, V);
			MaxV = FMath::Max(MaxV, V);
		}

		// One cell of margin each side: a landscape frame's axes are only near orthonormal. TakesCell decides in Run().
		const double FirstU = FMath::FloorToDouble(MinU) - 1;
		const double FirstV = FMath::FloorToDouble(MinV) - 1;
		const double EndU = FMath::CeilToDouble(MaxU) + 2;
		const double EndV = FMath::CeilToDouble(MaxV) + 2;

		const bool bFinite = FMath::IsFinite(FirstU) && FMath::IsFinite(FirstV) && FMath::IsFinite(EndU) && FMath::IsFinite(EndV);
		if (!bFinite || FMath::Max(FMath::Abs(FirstU), FMath::Abs(EndU)) > MaxWorldIndex || FMath::Max(FMath::Abs(FirstV), FMath::Abs(EndV)) > MaxWorldIndex
			|| (EndU - FirstU) * (EndV - FirstV) > MaxCandidateCells)
		{
			LogLatticeTooLarge(InContext);
			return false;
		}

		CandidateMin = FIntPoint(static_cast<int32>(FirstU), static_cast<int32>(FirstV));
		CandidateMax = FIntPoint(static_cast<int32>(EndU), static_cast<int32>(EndV));

		bPrepared = true;
		return true;
	}

	FBox FSurfaceJob::GetQueryBounds() const
	{
		// Cells [CandidateMin, CandidateMax) read nodes up to CandidateMax included, and the halo around them.
		const int32 Halo = GetHalo();
		const FIntPoint FirstNode = CandidateMin - FIntPoint(Halo, Halo);
		const FIntPoint LastNode = CandidateMax + FIntPoint(Halo, Halo);

		FBox2D Nodes(EForceInit::ForceInit);
		Nodes += GetNodePosition(FirstNode.X, FirstNode.Y);
		Nodes += GetNodePosition(LastNode.X, FirstNode.Y);
		Nodes += GetNodePosition(FirstNode.X, LastNode.Y);
		Nodes += GetNodePosition(LastNode.X, LastNode.Y);

		const FBox Bounds(FVector(Nodes.Min.X, Nodes.Min.Y, Domain.Min.Z), FVector(Nodes.Max.X, Nodes.Max.Y, Domain.Max.Z));
		return PreProjection.bNeedsLocalTransformation ? Bounds.TransformBy(PreProjection.Transform) : Bounds;
	}

	void FSurfaceJob::Run(FPCGExContext* InContext)
	{
		if (!bPrepared || !InContext || InContext->IsWorkCancelled())
		{
			return;
		}

		TRACE_CPUPROFILER_EVENT_SCOPE(PCGExIsolines::FSurfaceJob::Run);

		FSurfaceLattice Lattice;
		if (!BuildLattice(InContext, Lattice) || !Sample(InContext, Lattice))
		{
			return;
		}

		FLevelSet AutoLevels;
		const FLevelSet* Levels = ResolveLevels(InContext, Lattice, AutoLevels);
		if (!Levels || Levels->Num() == 0)
		{
			return;
		}

		FContourParams Params;
		Params.ShouldCancel = [InContext]() { return InContext->IsWorkCancelled(); };

		FContours Contours;
		switch (Contour(Lattice.Values, *Levels, Contours, Params))
		{
		case EContourResult::Success:
			break;
		case EContourResult::Cancelled:
			return;
		case EContourResult::TooManySegments:
			PCGE_LOG_C(Error, GraphAndLog, InContext, LOCTEXT("TooManyCrossings", "Too many line crossings for one surface: use fewer levels or a coarser Resolution."));
			return;
		default:
			checkNoEntry();
			return;
		}

		if (Contours.Lines.IsEmpty())
		{
			return;
		}

		TArray<FVector> Positions;
		BuildPositions(Lattice, *Levels, Contours, Positions);

		if (Config->bCutAtDomain)
		{
			CutAtDomain(Lattice, Contours, Positions);
		}

		if (Config->bClipToBoundingShape && BoundingShape)
		{
			ClipToBoundingShape(Contours, Positions);
		}

		TArray<FOutputLine> Lines;
		SelectLines(*Levels, Contours, Positions, Lines);

		if (Lines.IsEmpty() || InContext->IsWorkCancelled())
		{
			return;
		}

		switch (Config->OutputMode)
		{
		case EPCGExIsolineOutputMode::Paths:
			WritePaths(InContext, Lattice, Contours, Lines, Positions);
			break;
		case EPCGExIsolineOutputMode::Merged:
			WriteMerged(Lattice, Contours, Lines, Positions);
			break;
		default:
			checkNoEntry();
			break;
		}
	}

	bool FSurfaceJob::BuildLattice(FPCGExContext* InContext, FSurfaceLattice& OutLattice)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(PCGExIsolines::FSurfaceJob::BuildLattice);

		const int32 NumCandidateRows = CandidateMax.Y - CandidateMin.Y;
		TArray<FIntPoint> Spans;
		Spans.SetNumUninitialized(NumCandidateRows);

		// The cells taken in a row are contiguous: the node position is monotone along a row and the domain is a box.
		PCGExMT::ParallelOrSequential(NumCandidateRows, [&](const int32 Row)
		{
			const int32 J = CandidateMin.Y + Row;
			int32 First = CandidateMin.X;
			int32 End = CandidateMax.X;
			while (First < End && !TakesCell(First, J))
			{
				First++;
			}

			while (End > First && !TakesCell(End - 1, J))
			{
				End--;
			}

			Spans[Row] = FIntPoint(First, End);
		}, 256);

		int32 FirstRow = MAX_int32;
		int32 EndRow = 0;
		int32 FirstCell = MAX_int32;
		int32 EndCell = MIN_int32;
		for (int32 Row = 0; Row < NumCandidateRows; Row++)
		{
			const FIntPoint& Span = Spans[Row];
			if (Span.X < Span.Y)
			{
				FirstRow = FMath::Min(FirstRow, Row);
				EndRow = Row + 1;
				FirstCell = FMath::Min(FirstCell, Span.X);
				EndCell = FMath::Max(EndCell, Span.Y);
			}
		}

		if (FirstRow >= EndRow)
		{
			bDomainHoldsNoNode = !Config->bCutAtDomain;
			return false;
		}

		// The lattice holds the owned cells and the halo around them, which is sampled and never contoured.
		const int32 Halo = GetHalo();
		const bool bElevation = Config->Source == EPCGExIsolineSource::Elevation;
		const int32 NumU = EndCell - FirstCell + 1 + Halo * 2;
		const int32 NumV = EndRow - FirstRow + 1 + Halo * 2;
		if (!OutLattice.Values.Init(NumU, NumV, bElevation ? ElevationBias : 0))
		{
			PCGExIsolineSampling::LogLatticeTooLarge(InContext);
			return false;
		}

		const FIntPoint Origin(FirstCell - Halo, CandidateMin.Y + FirstRow - Halo);
		OutLattice.Values.Origin = Origin;

		bool bEveryCell = Halo == 0;
		for (int32 Row = FirstRow; bEveryCell && Row < EndRow; Row++)
		{
			bEveryCell = Spans[Row].X == FirstCell && Spans[Row].Y == EndCell;
		}

		if (!bEveryCell)
		{
			TArray<FIntPoint>& RowSpans = OutLattice.Values.RowSpans;
			RowSpans.Init(FIntPoint::ZeroValue, NumV - 1);
			for (int32 Row = FirstRow; Row < EndRow; Row++)
			{
				RowSpans[Row - FirstRow + Halo] = FIntPoint(Spans[Row].X - Origin.X, Spans[Row].Y - Origin.X);
			}
		}

		if (!bElevation)
		{
			OutLattice.Heights.SetNumZeroed(OutLattice.Values.NumNodes());
		}

		if (bKeepNodePositions)
		{
			OutLattice.Positions.SetNumZeroed(OutLattice.Values.NumNodes());
		}

		return true;
	}

	bool FSurfaceJob::Sample(FPCGExContext* InContext, FSurfaceLattice& InOutLattice)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(PCGExIsolines::FSurfaceJob::Sample);

		FLattice& Values = InOutLattice.Values;
		const int32 NumU = Values.NumU;
		const int32 NumV = Values.NumV;
		const int32 RowsPerBlock = FMath::Max(1, PCGExIsolineSampling::SampledNodesPerBlock / NumU);
		const int32 NumBlocks = FMath::DivideAndRoundUp(NumV, RowsPerBlock);

		const int32 Halo = GetHalo();
		const bool bElevation = Config->Source == EPCGExIsolineSource::Elevation;
		const bool bNeedsMetadata = Config->Model.ReadsMetadata();
		const FBox LocalBounds(-Config->PointExtents, Config->PointExtents);

		// Projects lattice node (InI, InRow) from InPull lattice steps off its position. True when the node got its sample.
		const auto SampleNode = [&](const int32 InI, const int32 InRow, const FVector2D& InPull, PCGExDensitySampling::FChannelReader& InReader, UPCGMetadata* InScratch)
		{
			const FVector2D NodePosition = GetNodePosition(Values.Origin.X + InI, Values.Origin.Y + InRow)
				+ Frame.AxisU * (Frame.Step.X * InPull.X) + Frame.AxisV * (Frame.Step.Y * InPull.Y);

			FPCGPoint Point;
			if (!Surface->ProjectPoint(FTransform(PreProjection.Get(NodePosition)), LocalBounds, Config->ProjectionParams, Point, InScratch))
			{
				return false;
			}

			const int32 Node = Values.GetNode(InI, InRow);
			const FVector Location = Point.Transform.GetLocation();

			if (bElevation)
			{
				Values.Set(Node, Location.Z);
			}
			else
			{
				// A height that does not fit leaves the node missing: the value is never set.
				const double Height = Location.Z - ElevationBias;
				if (!FMath::IsFinite(Height) || FMath::Abs(Height) > TNumericLimits<FValue>::Max())
				{
					return false;
				}

				float Value = 0;
				InReader.Read(InScratch, Point, &Value);
				Values.Set(Node, Value);
				InOutLattice.Heights[Node] = static_cast<FValue>(Height);
			}

			if (bKeepNodePositions)
			{
				InOutLattice.Positions[Node] = Location;
			}

			return Values.Valid[Node] != 0;
		};

		// Runs InBody once per unit of work, each with its own channel reader and scratch metadata.
		const auto ForEachUnit = [&](const int32 InNum, const TFunctionRef<void(int32, PCGExDensitySampling::FChannelReader&, UPCGMetadata*)> InBody)
		{
			PCGExMT::ParallelOrSequential(InNum, [&](const int32 Unit)
			{
				if (InContext->IsWorkCancelled())
				{
					return;
				}

				PCGExDensitySampling::FChannelReader Reader(Config->Model);
				UPCGMetadata* Scratch = bNeedsMetadata ? PCGExSurfaceSampling::CreateScratchMetadata(InContext, Surface) : nullptr;
				if (bNeedsMetadata && !Scratch)
				{
					return;
				}

				InBody(Unit, Reader, Scratch);

				if (Scratch)
				{
					{
						FScopeLock Lock(&MissingLock);
						Reader.GetMissingAttributes(MissingAttributes);
					}

					PCGExSurfaceSampling::ReleaseScratchMetadata(InContext, Scratch);
				}
			}, 1, EParallelForFlags::Unbalanced);
		};

		ForEachUnit(NumBlocks, [&](const int32 Block, PCGExDensitySampling::FChannelReader& InReader, UPCGMetadata* InScratch)
		{
			const int32 RowEnd = FMath::Min(NumV, (Block + 1) * RowsPerBlock);
			for (int32 Row = Block * RowsPerBlock; Row < RowEnd; Row++)
			{
				int32 FirstNode = 0;
				int32 LastNode = -1;
				PCGExIsolineSampling::GetSampledNodes(Values, Row, Halo, FirstNode, LastNode);

				for (int32 I = FirstNode; I <= LastNode; I++)
				{
					SampleNode(I, Row, FVector2D::ZeroVector, InReader, InScratch);
				}
			}
		});

		if (InContext->IsWorkCancelled())
		{
			return false;
		}

		// Rim nodes: found first, from the samples as the pass above left them, then projected again. A retry writes its
		// own node only, so which nodes are retried does not depend on threading.
		TArray<TArray<int32>> RimNodes;
		RimNodes.SetNum(NumBlocks);

		PCGExMT::ParallelOrSequential(NumBlocks, [&](const int32 Block)
		{
			const int32 RowEnd = FMath::Min(NumV, (Block + 1) * RowsPerBlock);
			for (int32 Row = Block * RowsPerBlock; Row < RowEnd; Row++)
			{
				int32 FirstNode = 0;
				int32 LastNode = -1;
				PCGExIsolineSampling::GetSampledNodes(Values, Row, Halo, FirstNode, LastNode);

				for (int32 I = FirstNode; I <= LastNode; I++)
				{
					if (!Values.Valid[Values.GetNode(I, Row)] && PCGExIsolineSampling::HasSampledNeighbor(Values, I, Row))
					{
						RimNodes[Block].Add(Values.GetNode(I, Row));
					}
				}
			}
		}, 1, EParallelForFlags::Unbalanced);

		TArray<int32> RimBlocks;
		for (int32 Block = 0; Block < NumBlocks; Block++)
		{
			if (!RimNodes[Block].IsEmpty())
			{
				RimBlocks.Add(Block);
			}
		}

		ForEachUnit(RimBlocks.Num(), [&](const int32 Index, PCGExDensitySampling::FChannelReader& InReader, UPCGMetadata* InScratch)
		{
			for (const int32 Node : RimNodes[RimBlocks[Index]])
			{
				for (const int32* Direction : PCGExIsolineSampling::RimDirections)
				{
					const FVector2D Pull(Direction[0] * PCGExIsolineSampling::RimPull, Direction[1] * PCGExIsolineSampling::RimPull);
					if (SampleNode(Node % NumU, Node / NumU, Pull, InReader, InScratch))
					{
						break;
					}
				}
			}
		});

		return !InContext->IsWorkCancelled();
	}

	const FLevelSet* FSurfaceJob::ResolveLevels(FPCGExContext* InContext, const FSurfaceLattice& InLattice, FLevelSet& OutAutoLevels) const
	{
		bool bResolved = false;
		double MinValue = 0;
		double MaxValue = 0;

		switch (Config->LevelMode)
		{
		case EPCGExIsolineLevelMode::Range:
		case EPCGExIsolineLevelMode::List:
			return &Config->Levels;
		case EPCGExIsolineLevelMode::AutoIncrement:
			if (!InLattice.Values.GetValueRange(MinValue, MaxValue))
			{
				return nullptr;
			}

			bResolved = OutAutoLevels.InitAutoIncrement(Config->Offset, Config->Increment, MinValue, MaxValue);
			break;
		case EPCGExIsolineLevelMode::AutoCount:
			if (!InLattice.Values.GetValueRange(MinValue, MaxValue))
			{
				return nullptr;
			}

			bResolved = OutAutoLevels.InitAutoCount(Config->Count, MinValue, MaxValue);
			break;
		default:
			checkNoEntry();
			return nullptr;
		}

		if (!bResolved)
		{
			PCGE_LOG_C(Error, GraphAndLog, InContext, LOCTEXT("TooManyAutoLevels", "Too many levels inside the sampled values: raise Increment or lower Count."));
			return nullptr;
		}

		return &OutAutoLevels;
	}

	FVector2D FSurfaceJob::GetVertexGridPosition(const FVector2D& InVertex) const
	{
		return Frame.Origin + Frame.AxisU * (Frame.Step.X * InVertex.X) + Frame.AxisV * (Frame.Step.Y * InVertex.Y);
	}

	FVector FSurfaceJob::GetVertexPosition(const FSurfaceLattice& InLattice, const FVector2D& InVertex, const double InLevel) const
	{
		const bool bElevation = Config->Source == EPCGExIsolineSource::Elevation;

		int32 NodeA = 0;
		int32 NodeB = 0;
		double Alpha = 0;
		PCGExIsolineSampling::GetVertexEdge(InLattice.Values, InVertex, NodeA, NodeB, Alpha);

		if (bKeepNodePositions)
		{
			FVector Position = FMath::Lerp(InLattice.Positions[NodeA], InLattice.Positions[NodeB], Alpha);
			if (bElevation)
			{
				Position.Z = InLevel;
			}

			return Position;
		}

		const FVector2D GridPosition = GetVertexGridPosition(InVertex);
		if (bElevation)
		{
			return FVector(GridPosition.X, GridPosition.Y, InLevel);
		}

		const double Height = FMath::Lerp(static_cast<double>(InLattice.Heights[NodeA]), static_cast<double>(InLattice.Heights[NodeB]), Alpha);
		return FVector(GridPosition.X, GridPosition.Y, Height + ElevationBias);
	}

	void FSurfaceJob::BuildPositions(const FSurfaceLattice& InLattice, const FLevelSet& InLevels, const FContours& InContours, TArray<FVector>& OutPositions) const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(PCGExIsolines::FSurfaceJob::BuildPositions);

		OutPositions.SetNumUninitialized(InContours.Vertices.Num());

		PCGExMT::ParallelOrSequential(InContours.Lines.Num(), [&](const int32 LineIndex)
		{
			const FLine& Line = InContours.Lines[LineIndex];
			const double Level = InLevels[Line.Level];
			for (int32 Vertex = Line.FirstVertex; Vertex < Line.FirstVertex + Line.NumVertices; Vertex++)
			{
				OutPositions[Vertex] = GetVertexPosition(InLattice, InContours.Vertices[Vertex], Level);
			}
		}, 16, EParallelForFlags::Unbalanced);
	}

	FVector FSurfaceJob::GetNodeSurfacePosition(const FSurfaceLattice& InLattice, const int32 InNode) const
	{
		if (bKeepNodePositions)
		{
			return InLattice.Positions[InNode];
		}

		const FLattice& Values = InLattice.Values;
		const FVector2D GridPosition = GetNodePosition(Values.Origin.X + InNode % Values.NumU, Values.Origin.Y + InNode / Values.NumU);
		const FValue Height = Config->Source == EPCGExIsolineSource::Elevation ? Values.Values[InNode] : InLattice.Heights[InNode];
		return FVector(GridPosition.X, GridPosition.Y, Height);
	}

	void FSurfaceJob::GetNodeFrame(const FSurfaceLattice& InLattice, const int32 InNode, FVector2D& OutGradient, FVector& OutNormal) const
	{
		const FLattice& Values = InLattice.Values;
		const int32 I = InNode % Values.NumU;
		const int32 J = InNode / Values.NumU;

		// Along one lattice axis: from the previous node to the next where both exist, else from or to the node itself.
		const auto GetSpan = [&](const int32 InStride, const bool bInHasPrevious, const bool bInHasNext, FVector& OutTangent, double& OutDelta)
		{
			const int32 Previous = bInHasPrevious && Values.Valid[InNode - InStride] ? InNode - InStride : InNode;
			const int32 Next = bInHasNext && Values.Valid[InNode + InStride] ? InNode + InStride : InNode;
			OutTangent = GetNodeSurfacePosition(InLattice, Next) - GetNodeSurfacePosition(InLattice, Previous);
			OutDelta = static_cast<double>(Values.Values[Next]) - static_cast<double>(Values.Values[Previous]);
		};

		FVector TangentU = FVector::ZeroVector;
		FVector TangentV = FVector::ZeroVector;
		double DeltaU = 0;
		double DeltaV = 0;
		GetSpan(1, I > 0, I + 1 < Values.NumU, TangentU, DeltaU);
		GetSpan(Values.NumU, J > 0, J + 1 < Values.NumV, TangentV, DeltaV);

		// The gradient G is horizontal and satisfies G . TangentU = DeltaU and G . TangentV = DeltaV.
		const double Determinant = TangentU.X * TangentV.Y - TangentU.Y * TangentV.X;
		if (FMath::Abs(Determinant) <= UE_DOUBLE_SMALL_NUMBER)
		{
			OutGradient = FVector2D::ZeroVector;
			OutNormal = FVector::UpVector;
			return;
		}

		OutGradient = FVector2D((DeltaU * TangentV.Y - DeltaV * TangentU.Y) / Determinant, (TangentU.X * DeltaV - TangentV.X * DeltaU) / Determinant);
		OutNormal = (TangentU ^ TangentV).GetSafeNormal() * FMath::Sign(Determinant);
	}

	void FSurfaceJob::GetVertexFrame(const FSurfaceLattice& InLattice, const FVector2D& InVertex, FVector2D& OutGradient, FVector& OutNormal) const
	{
		const FLattice& Values = InLattice.Values;
		const double LocalU = InVertex.X - Values.Origin.X;
		const double LocalV = InVertex.Y - Values.Origin.Y;
		const int32 I = FMath::Clamp(FMath::FloorToInt32(LocalU), 0, Values.NumU - 1);
		const int32 J = FMath::Clamp(FMath::FloorToInt32(LocalV), 0, Values.NumV - 1);
		const double AlongU = FMath::Clamp(LocalU - I, 0.0, 1.0);
		const double AlongV = FMath::Clamp(LocalV - J, 0.0, 1.0);

		// Bilinear over the cell. A vertex on a lattice edge weighs that edge's two nodes only; a cut point, which sits
		// inside a contoured cell, weighs its four.
		const double Weights[4] = {(1 - AlongU) * (1 - AlongV), AlongU * (1 - AlongV), (1 - AlongU) * AlongV, AlongU * AlongV};
		const int32 Offsets[4] = {0, 1, Values.NumU, Values.NumU + 1};

		OutGradient = FVector2D::ZeroVector;
		FVector NormalSum = FVector::ZeroVector;
		for (int32 Corner = 0; Corner < 4; Corner++)
		{
			if (Weights[Corner] <= 0)
			{
				continue;
			}

			FVector2D Gradient = FVector2D::ZeroVector;
			FVector Normal = FVector::UpVector;
			GetNodeFrame(InLattice, Values.GetNode(I, J) + Offsets[Corner], Gradient, Normal);
			OutGradient += Gradient * Weights[Corner];
			NormalSum += Normal * Weights[Corner];
		}

		OutNormal = NormalSum.GetSafeNormal(UE_SMALL_NUMBER, FVector::UpVector);
	}

	void FSurfaceJob::CutAtDomain(const FSurfaceLattice& InLattice, FContours& InOutContours, TArray<FVector>& InOutPositions) const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(PCGExIsolines::FSurfaceJob::CutAtDomain);

		const int32 NumLines = InOutContours.Lines.Num();
		TArray<int8> WholeLines;
		WholeLines.SetNumUninitialized(NumLines);

		// The domain is convex: a line with every vertex in it has every segment in it.
		PCGExMT::ParallelOrSequential(NumLines, [&](const int32 LineIndex)
		{
			bool bWhole = true;
			for (const FVector2D& Vertex : InOutContours.GetVertices(InOutContours.Lines[LineIndex]))
			{
				const FVector2D Position = GetVertexGridPosition(Vertex);
				if (Position.X < DomainXY.Min.X || Position.X > DomainXY.Max.X || Position.Y < DomainXY.Min.Y || Position.Y > DomainXY.Max.Y)
				{
					bWhole = false;
					break;
				}
			}

			WholeLines[LineIndex] = bWhole ? 1 : 0;
		}, 64, EParallelForFlags::Unbalanced);

		if (!WholeLines.Contains(0))
		{
			return;
		}

		const TArray<FVector2D>& Vertices = InOutContours.Vertices;
		PCGExIsolineSampling::ClipLines(InOutContours, InOutPositions, WholeLines, [&](const int32 InA, const int32 InB, double& OutStart, double& OutEnd)
		{
			return PCGExIsolineSampling::ClipSegmentToBox(DomainXY, GetVertexGridPosition(Vertices[InA]), GetVertexGridPosition(Vertices[InB]), OutStart, OutEnd);
		});
	}

	void FSurfaceJob::ClipToBoundingShape(FContours& InOutContours, TArray<FVector>& InOutPositions) const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(PCGExIsolines::FSurfaceJob::ClipToBoundingShape);

		const int32 NumLines = InOutContours.Lines.Num();
		const FBox LocalBounds(-Config->PointExtents, Config->PointExtents);

		// Per vertex: whether the shape holds the middle of the segment to the next vertex. An open line's last has none.
		TArray<int8> KeptSegments;
		KeptSegments.SetNumZeroed(InOutPositions.Num());
		TArray<int8> WholeLines;
		WholeLines.SetNumUninitialized(NumLines);

		PCGExMT::ParallelOrSequential(NumLines, [&](const int32 LineIndex)
		{
			const FLine& Line = InOutContours.Lines[LineIndex];
			const int32 NumSegments = Line.bClosed ? Line.NumVertices : Line.NumVertices - 1;

			bool bWhole = true;
			for (int32 Segment = 0; Segment < NumSegments; Segment++)
			{
				const int32 A = Line.FirstVertex + Segment;
				const int32 B = Line.FirstVertex + (Segment + 1) % Line.NumVertices;

				FPCGPoint Point;
				const bool bKept = BoundingShape->SamplePoint(FTransform((InOutPositions[A] + InOutPositions[B]) * 0.5), LocalBounds, Point, nullptr);
				KeptSegments[A] = bKept ? 1 : 0;
				bWhole &= bKept;
			}

			WholeLines[LineIndex] = bWhole ? 1 : 0;
		}, 16, EParallelForFlags::Unbalanced);

		if (!WholeLines.Contains(0))
		{
			return;
		}

		PCGExIsolineSampling::ClipLines(InOutContours, InOutPositions, WholeLines, [&](const int32 InA, const int32 InB, double& OutStart, double& OutEnd)
		{
			return KeptSegments[InA] != 0;
		});
	}

	void FSurfaceJob::SelectLines(const FLevelSet& InLevels, const FContours& InContours, const TConstArrayView<FVector> InPositions, TArray<FOutputLine>& OutLines) const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(PCGExIsolines::FSurfaceJob::SelectLines);

		const int32 NumLines = InContours.Lines.Num();
		TArray<int8> Keep;
		Keep.Init(1, NumLines);

		if (Config->bUseMinPointCount || Config->bUseMinLength)
		{
			PCGExMT::ParallelOrSequential(NumLines, [&](const int32 LineIndex)
			{
				const FLine& Line = InContours.Lines[LineIndex];
				if (Config->bUseMinPointCount && Line.NumVertices < Config->MinPointCount)
				{
					Keep[LineIndex] = 0;
					return;
				}

				if (!Config->bUseMinLength)
				{
					return;
				}

				const TConstArrayView<FVector> Points = InPositions.Slice(Line.FirstVertex, Line.NumVertices);
				double Length = Line.bClosed ? FVector::Dist(Points.Last(), Points[0]) : 0;
				for (int32 i = 1; i < Points.Num(); i++)
				{
					Length += FVector::Dist(Points[i - 1], Points[i]);
				}

				Keep[LineIndex] = Length >= Config->MinLength ? 1 : 0;
			}, 64, EParallelForFlags::Unbalanced);
		}

		int32 Offset = 0;
		for (int32 LineIndex = 0; LineIndex < NumLines; LineIndex++)
		{
			if (!Keep[LineIndex])
			{
				continue;
			}

			const FLine& Line = InContours.Lines[LineIndex];
			FOutputLine& OutLine = OutLines.Emplace_GetRef();
			OutLine.Line = LineIndex;
			OutLine.Offset = Offset;
			OutLine.Level = InLevels[Line.Level];
			OutLine.LevelIndex = Line.Level;
			OutLine.bMajor = Config->bMarkMajor && InLevels.IsMajor(Line.Level, Config->MajorEvery);
			if (Config->bWriteEnclosure && Line.bClosed)
			{
				// In lattice coordinates, so a mirrored lattice frame cannot flip it.
				OutLine.Enclosure = InContours.GetSignedArea(Line) < 0 ? 1 : -1;
			}

			Offset += Line.NumVertices;
		}
	}

	void FSurfaceJob::FillLine(
		const FSurfaceLattice& InLattice, const FContours& InContours, const FOutputLine& InLine, const int32 InLineIndex, const int32 InOffset,
		const TArrayView<FVector> InOutPositions, UPCGBasePointData* OutData, const FPointWriters& InWriters) const
	{
		using namespace PCGExIsolineSampling;

		const FLine& Line = InContours.Lines[InLine.Line];
		const int32 Num = Line.NumVertices;
		const TArrayView<FVector> Points = InOutPositions.Slice(Line.FirstVertex, Num);
		const TConstArrayView<FVector2D> Vertices = InContours.GetVertices(Line);

		if (EnumHasAnyFlags(OutData->GetAllocatedProperties(), EPCGPointNativeProperties::MetadataEntry))
		{
			TPCGValueRange<int64> MetadataEntries = OutData->GetMetadataEntryValueRange();
			for (int32 i = 0; i < Num; i++)
			{
				MetadataEntries[InOffset + i] = PCGInvalidEntryKey;
			}

			if (Config->bOutputSurfaceAttributes)
			{
				TPCGValueRange<FVector4> Colors = OutData->GetColorValueRange(false);
				UPCGMetadata* OutMetadata = OutData->Metadata.Get();
				const FBox LocalBounds(-Config->PointExtents, Config->PointExtents);

				for (int32 i = 0; i < Num; i++)
				{
					FPCGPoint Point;
					if (Surface->ProjectPoint(FTransform(PreProjection.Get(GetVertexGridPosition(Vertices[i]))), LocalBounds, Config->ProjectionParams, Point, OutMetadata))
					{
						Points[i] = Point.Transform.GetLocation();
						MetadataEntries[InOffset + i] = Point.MetadataEntry;
					}

					Colors[InOffset + i] = Point.Color;
				}
			}
		}

		// The surface frames, once: the rotation and the point values both read them.
		TArray<FVector2D> Gradients;
		TArray<FVector> Normals;
		if (Config->NeedsSurfaceFrame())
		{
			Gradients.SetNumUninitialized(Num);
			Normals.SetNumUninitialized(Num);
			for (int32 i = 0; i < Num; i++)
			{
				GetVertexFrame(InLattice, Vertices[i], Gradients[i], Normals[i]);
			}
		}

		// Between the neighbors on each side; an open line's ends have one. Zero when they coincide.
		const auto GetTangent = [&](const int32 InIndex)
		{
			const int32 Previous = InIndex > 0 ? InIndex - 1 : (Line.bClosed ? Num - 1 : InIndex);
			const int32 Next = InIndex + 1 < Num ? InIndex + 1 : (Line.bClosed ? 0 : InIndex);
			return (Points[Next] - Points[Previous]).GetSafeNormal();
		};

		TPCGValueRange<FTransform> Transforms = OutData->GetTransformValueRange(false);

		switch (Config->Orientation)
		{
		case EPCGExIsolineOrientation::AlongLine:
			for (int32 i = 0; i < Num; i++)
			{
				const FVector Tangent = GetTangent(i);
				Transforms[InOffset + i] = FTransform(Tangent.IsZero() ? FQuat::Identity : FRotationMatrix::MakeFromXZ(Tangent, FVector::UpVector).ToQuat(), Points[i]);
			}
			break;
		case EPCGExIsolineOrientation::AlongLineAndNormal:
			for (int32 i = 0; i < Num; i++)
			{
				const FVector Tangent = GetTangent(i);
				Transforms[InOffset + i] = FTransform(Tangent.IsZero() ? FQuat::Identity : FRotationMatrix::MakeFromZX(Normals[i], Tangent).ToQuat(), Points[i]);
			}
			break;
		default:
			checkNoEntry();
			[[fallthrough]];
		case EPCGExIsolineOrientation::None:
			for (int32 i = 0; i < Num; i++)
			{
				Transforms[InOffset + i] = FTransform(Points[i]);
			}
			break;
		}

		TPCGValueRange<int32> Seeds = OutData->GetSeedValueRange(false);
		for (int32 i = 0; i < Num; i++)
		{
			Seeds[InOffset + i] = PCGHelpers::ComputeSeedFromPosition(Points[i]);
		}

		FillValue<double>(InWriters.Level, InOffset, Num, InLine.Level);
		FillValue<int32>(InWriters.LevelIndex, InOffset, Num, InLine.LevelIndex);
		FillValue<int32>(InWriters.LineIndex, InOffset, Num, InLineIndex);
		FillValue<bool>(InWriters.Major, InOffset, Num, InLine.bMajor);
		FillValue<int32>(InWriters.Enclosure, InOffset, Num, InLine.Enclosure);

		if (InWriters.Steepness)
		{
			// Elevation rises in cm per cm, so its steepness is an angle; any other value rises per meter.
			PCGExData::TBuffer<double>& Writer = *InWriters.Steepness;
			if (Config->Source == EPCGExIsolineSource::Elevation)
			{
				for (int32 i = 0; i < Num; i++)
				{
					Writer.SetValue(InOffset + i, FMath::RadiansToDegrees(FMath::Atan(Gradients[i].Size())));
				}
			}
			else
			{
				for (int32 i = 0; i < Num; i++)
				{
					Writer.SetValue(InOffset + i, Gradients[i].Size() * 100.0);
				}
			}
		}

		if (InWriters.Uphill)
		{
			PCGExData::TBuffer<FVector>& Writer = *InWriters.Uphill;
			for (int32 i = 0; i < Num; i++)
			{
				const double Slope = Gradients[i].Size();
				Writer.SetValue(InOffset + i, Slope > FlatGradient ? FVector(Gradients[i].X / Slope, Gradients[i].Y / Slope, 0) : FVector::ZeroVector);
			}
		}

		if (InWriters.Normal)
		{
			PCGExData::TBuffer<FVector>& Writer = *InWriters.Normal;
			for (int32 i = 0; i < Num; i++)
			{
				Writer.SetValue(InOffset + i, Normals[i]);
			}
		}
	}

	void FSurfaceJob::WritePaths(FPCGExContext* InContext, const FSurfaceLattice& InLattice, const FContours& InContours, const TArray<FOutputLine>& InLines, const TArrayView<FVector> InOutPositions)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(PCGExIsolines::FSurfaceJob::WritePaths);

		const int32 NumLines = InLines.Num();
		Outputs.Reset();
		Outputs.SetNum(NumLines);

		// Point attributes and surface attributes both hang off metadata entries.
		const bool bPointValues = Config->WritesPointValues();
		EPCGPointNativeProperties Properties = EPCGPointNativeProperties::Transform | EPCGPointNativeProperties::Seed;
		if (bPointValues || Config->bOutputSurfaceAttributes)
		{
			Properties |= EPCGPointNativeProperties::MetadataEntry;
		}

		if (Config->bOutputSurfaceAttributes)
		{
			Properties |= EPCGPointNativeProperties::Color;
		}

		const FString LevelTag = Config->LevelAttributeName.ToString();
		const FString LevelIndexTag = Config->LevelIndexAttributeName.ToString();
		const FString LineIndexTag = Config->LineIndexAttributeName.ToString();
		const FString MajorTag = Config->MajorAttributeName.ToString();
		const FString EnclosureTag = Config->EnclosureAttributeName.ToString();

		PCGExMT::ParallelOrSequential(NumLines, [&](const int32 LineIndex)
		{
			if (InContext->IsWorkCancelled())
			{
				return;
			}

			const TSharedPtr<PCGExData::FPointIO> Output = PCGExData::NewPointIO(InContext, Config->OutputPin, LineIndex);
			if (!Output->InitializeOutput<UPCGPointArrayData>(PCGExData::EIOInit::New))
			{
				return;
			}

			InitializeOutputData(Output);
			Output->Tags->Append(Tags);

			const FOutputLine& OutLine = InLines[LineIndex];
			const FLine& Line = InContours.Lines[OutLine.Line];
			UPCGBasePointData* OutData = Output->GetOut();
			PCGExPointArrayDataHelpers::SetNumPointsAllocated(OutData, Line.NumVertices, Properties);
			OutData->SetBoundsMin(-Config->PointExtents);
			OutData->SetBoundsMax(Config->PointExtents);

			FPointWriters Writers;
			TSharedPtr<PCGExData::FFacade> Facade;
			if (bPointValues)
			{
				Facade = MakeShared<PCGExData::FFacade>(Output.ToSharedRef());
				Writers.Init(Facade.ToSharedRef(), *Config, false);
			}

			FillLine(InLattice, InContours, OutLine, LineIndex, 0, InOutPositions, OutData, Writers);

			if (Facade)
			{
				Facade->WriteSynchronous();
			}

			PCGExPaths::Helpers::SetClosedLoop(OutData, Line.bClosed);

			if (Config->bWriteLevel)
			{
				(void)PCGExData::Helpers::SetDataValue<double>(OutData, Config->LevelAttributeName, OutLine.Level);
				Output->Tags->Set<double>(LevelTag, OutLine.Level);
			}

			if (Config->bWriteLevelIndex)
			{
				(void)PCGExData::Helpers::SetDataValue<int32>(OutData, Config->LevelIndexAttributeName, OutLine.LevelIndex);
				Output->Tags->Set<int32>(LevelIndexTag, OutLine.LevelIndex);
			}

			if (Config->bWriteLineIndex)
			{
				(void)PCGExData::Helpers::SetDataValue<int32>(OutData, Config->LineIndexAttributeName, LineIndex);
				Output->Tags->Set<int32>(LineIndexTag, LineIndex);
			}

			if (Config->bMarkMajor)
			{
				// The tag is only on major lines, so a tag filter can pick them.
				(void)PCGExData::Helpers::SetDataValue<bool>(OutData, Config->MajorAttributeName, OutLine.bMajor);
				if (OutLine.bMajor)
				{
					Output->Tags->AddRaw(MajorTag);
				}
			}

			if (Config->bWriteEnclosure)
			{
				(void)PCGExData::Helpers::SetDataValue<int32>(OutData, Config->EnclosureAttributeName, OutLine.Enclosure);
				Output->Tags->Set<int32>(EnclosureTag, OutLine.Enclosure);
			}

			Outputs[LineIndex] = Output;
		}, 16, EParallelForFlags::Unbalanced);
	}

	void FSurfaceJob::WriteMerged(const FSurfaceLattice& InLattice, const FContours& InContours, const TArray<FOutputLine>& InLines, const TArrayView<FVector> InOutPositions) const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(PCGExIsolines::FSurfaceJob::WriteMerged);

		if (!Outputs.IsValidIndex(0) || !Outputs[0] || InLines.IsEmpty())
		{
			return;
		}

		const TSharedPtr<PCGExData::FPointIO>& Output = Outputs[0];
		UPCGBasePointData* OutData = Output->GetOut();

		EPCGPointNativeProperties Properties = EPCGPointNativeProperties::Transform | EPCGPointNativeProperties::Seed | EPCGPointNativeProperties::MetadataEntry;
		if (Config->bOutputSurfaceAttributes)
		{
			Properties |= EPCGPointNativeProperties::Color;
		}

		const int32 NumPoints = InLines.Last().Offset + InContours.Lines[InLines.Last().Line].NumVertices;
		PCGExPointArrayDataHelpers::SetNumPointsAllocated(OutData, NumPoints, Properties);
		OutData->SetBoundsMin(-Config->PointExtents);
		OutData->SetBoundsMax(Config->PointExtents);

		FPointWriters Writers;
		TSharedPtr<PCGExData::FFacade> Facade;
		if (Config->WritesPointValues() || Config->bWriteLevel || Config->bWriteLevelIndex || Config->bWriteLineIndex || Config->bMarkMajor || Config->bWriteEnclosure)
		{
			Facade = MakeShared<PCGExData::FFacade>(Output.ToSharedRef());
			Writers.Init(Facade.ToSharedRef(), *Config, true);
		}

		PCGExMT::ParallelOrSequential(InLines.Num(), [&](const int32 LineIndex)
		{
			FillLine(InLattice, InContours, InLines[LineIndex], LineIndex, InLines[LineIndex].Offset, InOutPositions, OutData, Writers);
		}, 16, EParallelForFlags::Unbalanced);

		if (Facade)
		{
			Facade->WriteSynchronous();
		}
	}

#pragma endregion
}

#undef LOCTEXT_NAMESPACE
