// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Core/PCGExIsolineContouring.h"

#include "Algo/BinarySearch.h"
#include "Algo/Sort.h"
#include "Containers/BitArray.h"
#include "Core/PCGExMTCommon.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include <atomic>

namespace PCGExIsolineContouring
{
	using namespace PCGExIsolines;

	/** A range end that overshoots its last step by less than this share of a step still counts as on it. */
	constexpr double StepTolerance = 1e-6;

	/** Step indices stay exact as doubles below this (2^52). */
	constexpr double MaxStep = 4503599627370496.0;

	constexpr int32 CellsPerBand = 1 << 14;
	constexpr int32 NodesPerBlock = 1 << 16;

	/** Edges of a cell, by corner: 0 is c0-c1 (bottom), 1 is c1-c2 (right), 2 is c3-c2 (top), 3 is c0-c3 (left), with
	 *  c0 = (I, J), c1 = (I + 1, J), c2 = (I + 1, J + 1), c3 = (I, J + 1). Bit K of a case is set when corner K is at or
	 *  above the level. Each row is up to two (from, to) edge pairs, the higher side on the right of from -> to in (U, V).
	 *  Saddles (5, 10) are listed with a low center, which cuts each high corner off on its own. */
	constexpr int8 CaseSegments[16][4] = {
		{-1, -1, -1, -1}, {3, 0, -1, -1}, {0, 1, -1, -1}, {3, 1, -1, -1},
		{1, 2, -1, -1}, {3, 0, 1, 2}, {0, 2, -1, -1}, {3, 2, -1, -1},
		{2, 3, -1, -1}, {2, 0, -1, -1}, {0, 1, 2, 3}, {2, 1, -1, -1},
		{1, 3, -1, -1}, {1, 0, -1, -1}, {0, 3, -1, -1}, {-1, -1, -1, -1},
	};

	/** Saddles with a high center: the two high corners join, each low corner is cut off on its own. */
	constexpr int8 Case5HighCenter[4] = {3, 2, 1, 0};
	constexpr int8 Case10HighCenter[4] = {0, 3, 2, 1};

	/** A lattice edge is (Node << 1) | Axis: axis 0 joins the node to the next one along U, axis 1 along V. */
	struct FSegment
	{
		int32 Level = 0;
		int32 From = 0;
		int32 To = 0;
	};

	struct FLevelLines
	{
		TArray<FLine> Lines;
		TArray<FVector2D> Vertices;
	};

	void ForEach(const int32 InNum, const bool bInParallel, PCGExMT::FLoopBody InBody)
	{
		PCGExMT::ParallelOrSequential(InNum, InBody, bInParallel ? 2 : MAX_int32, EParallelForFlags::Unbalanced);
	}

	/** The levels as the lattice stores its values. Two levels may round to the same FValue; they then draw the same lines. */
	struct FLevelTable
	{
		TArray<FValue> Values;
		int32 Num = 0;
		FValue First = 0;
		FValue Last = 0;

		/** Uniform sets only: where the arithmetic guess of FirstAbove comes from. */
		bool bUniform = false;
		double Anchor = 0;
		double InvIncrement = 0;
		double FirstStep = 0;

		FLevelTable(const FLevelSet& InLevels, const double InBias)
		{
			Num = InLevels.Num();
			Values.SetNumUninitialized(Num);
			constexpr double Limit = TNumericLimits<FValue>::Max();
			for (int32 i = 0; i < Num; i++)
			{
				Values[i] = static_cast<FValue>(FMath::Clamp(InLevels[i] - InBias, -Limit, Limit));
			}

			First = Values[0];
			Last = Values[Num - 1];

			const double Increment = InLevels.GetIncrement();
			if (InLevels.IsUniform() && Increment > 0)
			{
				const double Inverse = 1.0 / Increment;
				if (FMath::IsFinite(Inverse))
				{
					bUniform = true;
					Anchor = InLevels.GetAnchor() - InBias;
					InvIncrement = Inverse;
					FirstStep = static_cast<double>(InLevels.GetFirstStep());
				}
			}
		}

		/** Index of the first level strictly above InValue. The guess only saves the search: the comparisons decide. */
		FORCEINLINE int32 FirstAbove(const FValue InValue) const
		{
			if (!bUniform)
			{
				return Algo::UpperBound(Values, InValue);
			}

			const double Guess = FMath::CeilToDouble((static_cast<double>(InValue) - Anchor) * InvIncrement) - FirstStep;
			int32 K = static_cast<int32>(FMath::Clamp(Guess, 0.0, static_cast<double>(Num)));
			while (K > 0 && Values[K - 1] > InValue)
			{
				K--;
			}
			while (K < Num && !(Values[K] > InValue))
			{
				K++;
			}

			return K;
		}
	};

	/** Appends the segments of one row of cells. Level K crosses a cell exactly when Min < Level <= Max over its corners.
	 *  False once the list alone is over MaxSegments. */
	bool ClassifyRow(const FLattice& InLattice, const FLevelTable& InTable, const int32 InRow, TArray<FSegment>& OutSegments)
	{
		const FValue* Values = InLattice.Values.GetData();
		const uint8* Valid = InLattice.Valid.GetData();
		const FValue* Levels = InTable.Values.GetData();
		const int32 NumLevels = InTable.Num;
		const int32 NumU = InLattice.NumU;

		int32 FirstCell = 0;
		int32 EndCell = NumU - 1;
		if (!InLattice.RowSpans.IsEmpty())
		{
			FirstCell = FMath::Max(FirstCell, InLattice.RowSpans[InRow].X);
			EndCell = FMath::Min(EndCell, InLattice.RowSpans[InRow].Y);
		}

		int32 N0 = InRow * NumU + FirstCell;
		for (const int32 RowEnd = InRow * NumU + EndCell; N0 < RowEnd; N0++)
		{
			const int32 N1 = N0 + 1;
			const int32 N3 = N0 + NumU;
			const int32 N2 = N3 + 1;

			if (!(Valid[N0] && Valid[N1] && Valid[N2] && Valid[N3]))
			{
				continue;
			}

			const FValue V0 = Values[N0];
			const FValue V1 = Values[N1];
			const FValue V2 = Values[N2];
			const FValue V3 = Values[N3];
			const FValue Min = FMath::Min(FMath::Min(V0, V1), FMath::Min(V2, V3));
			const FValue Max = FMath::Max(FMath::Max(V0, V1), FMath::Max(V2, V3));

			if (!(Min < InTable.Last) || Max < InTable.First)
			{
				continue;
			}

			for (int32 K = InTable.FirstAbove(Min); K < NumLevels && Levels[K] <= Max; K++)
			{
				const FValue Level = Levels[K];
				const int32 Case =
					static_cast<int32>(V0 >= Level)
					| (static_cast<int32>(V1 >= Level) << 1)
					| (static_cast<int32>(V2 >= Level) << 2)
					| (static_cast<int32>(V3 >= Level) << 3);

				const int8* Pairs = CaseSegments[Case];
				if (Case == 5 || Case == 10)
				{
					const double Center = (static_cast<double>(V0) + V1 + V2 + V3) * 0.25;
					if (Center >= static_cast<double>(Level))
					{
						Pairs = Case == 5 ? Case5HighCenter : Case10HighCenter;
					}
				}

				const int32 Edges[4] = {N0 << 1, (N1 << 1) | 1, N3 << 1, (N0 << 1) | 1};
				OutSegments.Add({K, Edges[Pairs[0]], Edges[Pairs[1]]});
				if (Pairs[2] >= 0)
				{
					OutSegments.Add({K, Edges[Pairs[2]], Edges[Pairs[3]]});
				}
			}

			if (OutSegments.Num() > MaxSegments)
			{
				return false;
			}
		}

		return true;
	}

	/** Where a level crosses a lattice edge, in lattice coordinates. One of the edge's two values is at or above the
	 *  level and the other below it, so they differ. */
	FORCEINLINE FVector2D GetCrossing(const FLattice& InLattice, const uint32 InEdge, const FValue InLevel)
	{
		const int32 Node = static_cast<int32>(InEdge >> 1);
		const bool bAlongV = (InEdge & 1u) != 0;
		const double A = InLattice.Values[Node];
		const double B = InLattice.Values[Node + (bAlongV ? InLattice.NumU : 1)];
		const double T = FMath::Clamp((static_cast<double>(InLevel) - A) / (B - A), 0.0, 1.0);

		// The fraction is added to the world index, not the local one: its rounding must not depend on the lattice.
		const int32 J = Node / InLattice.NumU;
		const double U = InLattice.Origin.X + (Node - J * InLattice.NumU);
		const double V = InLattice.Origin.Y + J;
		return bAlongV ? FVector2D(U, V + T) : FVector2D(U + T, V);
	}

	FORCEINLINE void AddVertex(FLevelLines& Out, const int32 InFirstVertex, const FVector2D& InVertex)
	{
		// A level passing exactly through a node crosses several of its edges at that one point.
		if (Out.Vertices.Num() == InFirstVertex || Out.Vertices.Last() != InVertex)
		{
			Out.Vertices.Add(InVertex);
		}
	}

	void EndLine(FLevelLines& Out, const int32 InFirstVertex, const int32 InLevelIndex, const bool bInClosed)
	{
		int32 Num = Out.Vertices.Num() - InFirstVertex;
		if (bInClosed)
		{
			while (Num > 1 && Out.Vertices[InFirstVertex + Num - 1] == Out.Vertices[InFirstVertex])
			{
				Num--;
			}
		}

		if (Num < (bInClosed ? 3 : 2))
		{
			Num = 0;
		}
		else
		{
			FLine& Line = Out.Lines.AddDefaulted_GetRef();
			Line.Level = InLevelIndex;
			Line.FirstVertex = InFirstVertex;
			Line.NumVertices = Num;
			Line.bClosed = bInClosed;
		}

		Out.Vertices.SetNum(InFirstVertex + Num, EAllowShrinking::No);
	}

	/** Chains one level's segments into lines. InSegments holds (From << 32) | To and is sorted in place. Within a level a
	 *  lattice edge starts at most one segment and ends at most one, so every segment has at most one successor. */
	void StitchLevel(const FLattice& InLattice, const FValue InLevel, const int32 InLevelIndex, const TArrayView<uint64> InSegments, FLevelLines& Out)
	{
		const int32 Num = InSegments.Num();
		Algo::Sort(InSegments);

		TArray<int32> Next;
		Next.SetNumUninitialized(Num);
		TBitArray<> bHasPrevious(false, Num);

		for (int32 i = 0; i < Num; i++)
		{
			const uint64 To = InSegments[i] & 0xFFFFFFFFull;
			const int32 Successor = Algo::LowerBound(InSegments, To << 32);
			if (Successor < Num && (InSegments[Successor] >> 32) == To)
			{
				Next[i] = Successor;
				bHasPrevious[Successor] = true;
			}
			else
			{
				Next[i] = INDEX_NONE;
			}
		}

		TBitArray<> bVisited(false, Num);

		// Open lines, from the segment nothing leads to.
		for (int32 Head = 0; Head < Num; Head++)
		{
			if (bHasPrevious[Head])
			{
				continue;
			}

			const int32 FirstVertex = Out.Vertices.Num();
			int32 Current = Head;
			for (;;)
			{
				bVisited[Current] = true;
				AddVertex(Out, FirstVertex, GetCrossing(InLattice, static_cast<uint32>(InSegments[Current] >> 32), InLevel));
				if (Next[Current] == INDEX_NONE)
				{
					break;
				}
				Current = Next[Current];
			}

			AddVertex(Out, FirstVertex, GetCrossing(InLattice, static_cast<uint32>(InSegments[Current] & 0xFFFFFFFFull), InLevel));
			EndLine(Out, FirstVertex, InLevelIndex, false);
		}

		// What is left is closed lines, each from its lowest edge.
		for (int32 Head = 0; Head < Num; Head++)
		{
			if (bVisited[Head])
			{
				continue;
			}

			const int32 FirstVertex = Out.Vertices.Num();
			int32 Current = Head;
			do
			{
				bVisited[Current] = true;
				AddVertex(Out, FirstVertex, GetCrossing(InLattice, static_cast<uint32>(InSegments[Current] >> 32), InLevel));
				Current = Next[Current];
			}
			while (Current != Head);

			EndLine(Out, FirstVertex, InLevelIndex, true);
		}
	}
}

namespace PCGExIsolines
{
#pragma region FLevelSet

	void FLevelSet::Reset()
	{
		Levels.Reset();
		bUniform = false;
		Anchor = 0;
		Increment = 0;
		FirstStep = 0;
	}

	bool FLevelSet::InitUniform(const double InAnchor, const double InIncrement, const int64 InFirstStep, const int64 InLastStep)
	{
		const int64 Count = InLastStep - InFirstStep + 1;
		if (Count > MaxLevels)
		{
			return false;
		}

		if (Count <= 0)
		{
			return true;
		}

		bUniform = true;
		Anchor = InAnchor;
		Increment = InIncrement;
		FirstStep = InFirstStep;

		Levels.SetNumUninitialized(static_cast<int32>(Count));
		for (int32 i = 0; i < Levels.Num(); i++)
		{
			Levels[i] = InAnchor + static_cast<double>(InFirstStep + i) * InIncrement;
		}

		return true;
	}

	bool FLevelSet::InitRange(const double InStart, const double InEnd, const double InIncrement)
	{
		Reset();

		if (!FMath::IsFinite(InStart) || !FMath::IsFinite(InEnd) || !FMath::IsFinite(InIncrement) || !(InIncrement > 0))
		{
			return false;
		}

		const double Steps = (InEnd - InStart) / InIncrement;
		if (!(FMath::Abs(Steps) <= MaxLevels))
		{
			return false;
		}

		const int64 LastStep = FMath::FloorToInt64(FMath::Abs(Steps) + PCGExIsolineContouring::StepTolerance);
		return Steps >= 0 ? InitUniform(InStart, InIncrement, 0, LastStep) : InitUniform(InStart, InIncrement, -LastStep, 0);
	}

	bool FLevelSet::InitList(const TConstArrayView<double> InValues)
	{
		Reset();

		Levels.Reserve(InValues.Num());
		for (const double Value : InValues)
		{
			if (FMath::IsFinite(Value))
			{
				Levels.Add(Value);
			}
		}

		Levels.Sort();

		int32 NumUnique = 0;
		for (int32 i = 0; i < Levels.Num(); i++)
		{
			if (NumUnique == 0 || Levels[i] != Levels[NumUnique - 1])
			{
				Levels[NumUnique++] = Levels[i];
			}
		}

		Levels.SetNum(NumUnique);

		if (NumUnique > MaxLevels)
		{
			Reset();
			return false;
		}

		return true;
	}

	bool FLevelSet::InitAutoIncrement(const double InOffset, const double InIncrement, const double InMin, const double InMax)
	{
		Reset();

		if (!FMath::IsFinite(InOffset) || !FMath::IsFinite(InIncrement) || !(InIncrement > 0))
		{
			return false;
		}

		if (!(InMin <= InMax))
		{
			return true;
		}

		const double FirstStepValue = FMath::CeilToDouble((InMin - InOffset) / InIncrement);
		const double LastStepValue = FMath::FloorToDouble((InMax - InOffset) / InIncrement);
		if (!(FMath::Abs(FirstStepValue) <= PCGExIsolineContouring::MaxStep) || !(FMath::Abs(LastStepValue) <= PCGExIsolineContouring::MaxStep))
		{
			return false;
		}

		return InitUniform(InOffset, InIncrement, static_cast<int64>(FirstStepValue), static_cast<int64>(LastStepValue));
	}

	bool FLevelSet::InitAutoCount(const int32 InCount, const double InMin, const double InMax)
	{
		Reset();

		if (InCount < 1 || InCount > MaxLevels)
		{
			return false;
		}

		if (!(InMin < InMax))
		{
			return true;
		}

		const double Step = (InMax - InMin) / (static_cast<double>(InCount) + 1.0);
		if (!FMath::IsFinite(InMin) || !FMath::IsFinite(Step))
		{
			return false;
		}

		return InitUniform(InMin + Step, Step, 0, InCount - 1);
	}

	bool FLevelSet::IsMajor(const int32 InIndex, const int32 InEvery) const
	{
		if (InEvery <= 0)
		{
			return false;
		}

		const int64 Step = bUniform ? FirstStep + InIndex : InIndex;
		return Step % InEvery == 0;
	}

#pragma endregion

#pragma region FLattice

	bool FLattice::Init(const int32 InNumU, const int32 InNumV, const double InBias)
	{
		NumU = 0;
		NumV = 0;
		Bias = InBias;
		Values.Reset();
		Valid.Reset();
		RowSpans.Reset();
		Origin = FIntPoint::ZeroValue;

		if (InNumU < 2 || InNumV < 2 || static_cast<int64>(InNumU) * InNumV > MaxLatticeNodes || !FMath::IsFinite(InBias))
		{
			return false;
		}

		NumU = InNumU;
		NumV = InNumV;
		Values.SetNumZeroed(NumU * NumV);
		Valid.SetNumZeroed(NumU * NumV);
		return true;
	}

	void FLattice::GetContouredNodes(const int32 InRow, int32& OutFirst, int32& OutLast) const
	{
		if (RowSpans.IsEmpty())
		{
			OutFirst = 0;
			OutLast = NumU - 1;
			return;
		}

		// A row of nodes borders the row of cells below it and the one above.
		OutFirst = MAX_int32;
		OutLast = -1;
		for (int32 CellRow = InRow - 1; CellRow <= InRow; CellRow++)
		{
			if (!RowSpans.IsValidIndex(CellRow))
			{
				continue;
			}

			const int32 FirstCell = FMath::Max(0, RowSpans[CellRow].X);
			const int32 EndCell = FMath::Min(NumU - 1, RowSpans[CellRow].Y);
			if (FirstCell < EndCell)
			{
				OutFirst = FMath::Min(OutFirst, FirstCell);
				OutLast = FMath::Max(OutLast, EndCell);
			}
		}
	}

	bool FLattice::GetValueRange(double& OutMin, double& OutMax, const bool bInParallel) const
	{
		using namespace PCGExIsolineContouring;

		struct FRange
		{
			FValue Min = TNumericLimits<FValue>::Max();
			FValue Max = TNumericLimits<FValue>::Lowest();
			bool bAny = false;
		};

		if (NumU <= 0 || NumV <= 0)
		{
			return false;
		}

		const int32 RowsPerBlock = FMath::Max(1, NodesPerBlock / NumU);
		TArray<FRange> Blocks;
		Blocks.SetNum(FMath::DivideAndRoundUp(NumV, RowsPerBlock));

		ForEach(Blocks.Num(), bInParallel, [&](const int32 Block)
		{
			FRange Range;
			const int32 RowEnd = FMath::Min(NumV, (Block + 1) * RowsPerBlock);
			for (int32 Row = Block * RowsPerBlock; Row < RowEnd; Row++)
			{
				int32 FirstNode = 0;
				int32 LastNode = -1;
				GetContouredNodes(Row, FirstNode, LastNode);
				if (FirstNode > LastNode)
				{
					continue;
				}

				for (int32 Node = GetNode(FirstNode, Row), End = GetNode(LastNode, Row); Node <= End; Node++)
				{
					if (Valid[Node])
					{
						Range.Min = FMath::Min(Range.Min, Values[Node]);
						Range.Max = FMath::Max(Range.Max, Values[Node]);
						Range.bAny = true;
					}
				}
			}

			Blocks[Block] = Range;
		});

		FRange Total;
		for (const FRange& Range : Blocks)
		{
			if (Range.bAny)
			{
				Total.Min = FMath::Min(Total.Min, Range.Min);
				Total.Max = FMath::Max(Total.Max, Range.Max);
				Total.bAny = true;
			}
		}

		if (!Total.bAny)
		{
			return false;
		}

		OutMin = static_cast<double>(Total.Min) + Bias;
		OutMax = static_cast<double>(Total.Max) + Bias;
		return true;
	}

#pragma endregion

#pragma region FContours

	void FContours::Reset()
	{
		Lines.Reset();
		Vertices.Reset();
	}

	double FContours::GetSignedArea(const FLine& InLine) const
	{
		if (!InLine.bClosed)
		{
			return 0;
		}

		// Relative to the first vertex: the products stay small wherever the line sits on the lattice.
		const TConstArrayView<FVector2D> Loop = GetVertices(InLine);
		const FVector2D Base = Loop[0];
		double Twice = 0;
		for (int32 i = 1; i + 1 < Loop.Num(); i++)
		{
			Twice += FVector2D::CrossProduct(Loop[i] - Base, Loop[i + 1] - Base);
		}

		return Twice * 0.5;
	}

#pragma endregion

#pragma region Contour

	EContourResult Contour(const FLattice& InLattice, const FLevelSet& InLevels, FContours& OutContours, const FContourParams& InParams)
	{
		using namespace PCGExIsolineContouring;

		TRACE_CPUPROFILER_EVENT_SCOPE(PCGExIsolines::Contour);

		OutContours.Reset();

		const int32 NumLevels = InLevels.Num();
		const int32 NumCellsU = InLattice.NumU - 1;
		const int32 NumCellsV = InLattice.NumV - 1;
		if (NumLevels == 0 || NumCellsU <= 0 || NumCellsV <= 0)
		{
			return EContourResult::Success;
		}

		check(static_cast<int64>(InLattice.NumU) * InLattice.NumV <= MaxLatticeNodes);
		check(InLattice.Values.Num() == InLattice.NumNodes() && InLattice.Valid.Num() == InLattice.NumNodes());
		check(InLattice.RowSpans.IsEmpty() || InLattice.RowSpans.Num() == NumCellsV);

		const FLevelTable Table(InLevels, InLattice.Bias);

		std::atomic<int64> NumSegments{0};
		std::atomic<bool> bCancelled{false};
		std::atomic<bool> bOverBudget{false};

		const auto ShouldStop = [&]()
		{
			if (bCancelled.load(std::memory_order_relaxed) || bOverBudget.load(std::memory_order_relaxed))
			{
				return true;
			}

			if (InParams.ShouldCancel && InParams.ShouldCancel())
			{
				bCancelled.store(true, std::memory_order_relaxed);
				return true;
			}

			return false;
		};

		// Classification: bands of rows, each into its own list.
		const int32 RowsPerBand = FMath::Max(1, CellsPerBand / NumCellsU);
		TArray<TArray<FSegment>> Bands;
		Bands.SetNum(FMath::DivideAndRoundUp(NumCellsV, RowsPerBand));

		{
			TRACE_CPUPROFILER_EVENT_SCOPE(PCGExIsolines::Contour::Classify);

			ForEach(Bands.Num(), InParams.bParallel, [&](const int32 Band)
			{
				if (ShouldStop())
				{
					return;
				}

				TArray<FSegment>& Segments = Bands[Band];
				const int32 RowEnd = FMath::Min(NumCellsV, (Band + 1) * RowsPerBand);
				for (int32 Row = Band * RowsPerBand; Row < RowEnd; Row++)
				{
					const int32 NumBefore = Segments.Num();
					const bool bInBudget = ClassifyRow(InLattice, Table, Row, Segments);

					const int64 NumAdded = Segments.Num() - NumBefore;
					if (NumSegments.fetch_add(NumAdded, std::memory_order_relaxed) + NumAdded > MaxSegments || !bInBudget)
					{
						bOverBudget.store(true, std::memory_order_relaxed);
						return;
					}
				}
			});
		}

		if (bCancelled.load())
		{
			return EContourResult::Cancelled;
		}

		if (bOverBudget.load())
		{
			return EContourResult::TooManySegments;
		}

		const int32 NumTotal = static_cast<int32>(NumSegments.load());
		if (NumTotal == 0)
		{
			return EContourResult::Success;
		}

		// Counting sort by level. The order inside a level does not matter: the stitch sorts it.
		TArray<int32> LevelStarts;
		TArray<uint64> Keys;

		{
			TRACE_CPUPROFILER_EVENT_SCOPE(PCGExIsolines::Contour::Bucket);

			LevelStarts.SetNumZeroed(NumLevels + 1);
			for (const TArray<FSegment>& Segments : Bands)
			{
				for (const FSegment& Segment : Segments)
				{
					LevelStarts[Segment.Level + 1]++;
				}
			}

			for (int32 Level = 0; Level < NumLevels; Level++)
			{
				LevelStarts[Level + 1] += LevelStarts[Level];
			}

			TArray<int32> Cursors(LevelStarts.GetData(), NumLevels);
			Keys.SetNumUninitialized(NumTotal);
			for (TArray<FSegment>& Segments : Bands)
			{
				for (const FSegment& Segment : Segments)
				{
					Keys[Cursors[Segment.Level]++] = (static_cast<uint64>(static_cast<uint32>(Segment.From)) << 32) | static_cast<uint32>(Segment.To);
				}

				Segments.Empty();
			}
		}

		TArray<int32> ActiveLevels;
		for (int32 Level = 0; Level < NumLevels; Level++)
		{
			if (LevelStarts[Level + 1] > LevelStarts[Level])
			{
				ActiveLevels.Add(Level);
			}
		}

		TArray<FLevelLines> PerLevel;
		PerLevel.SetNum(ActiveLevels.Num());

		{
			TRACE_CPUPROFILER_EVENT_SCOPE(PCGExIsolines::Contour::Stitch);

			ForEach(ActiveLevels.Num(), InParams.bParallel, [&](const int32 Index)
			{
				if (ShouldStop())
				{
					return;
				}

				const int32 Level = ActiveLevels[Index];
				const int32 Start = LevelStarts[Level];
				StitchLevel(InLattice, Table.Values[Level], Level, MakeArrayView(Keys.GetData() + Start, LevelStarts[Level + 1] - Start), PerLevel[Index]);
			});
		}

		if (bCancelled.load())
		{
			return EContourResult::Cancelled;
		}

		int32 NumLines = 0;
		int32 NumVertices = 0;
		for (const FLevelLines& Level : PerLevel)
		{
			NumLines += Level.Lines.Num();
			NumVertices += Level.Vertices.Num();
		}

		OutContours.Lines.Reserve(NumLines);
		OutContours.Vertices.Reserve(NumVertices);
		for (const FLevelLines& Level : PerLevel)
		{
			const int32 VertexOffset = OutContours.Vertices.Num();
			for (FLine Line : Level.Lines)
			{
				Line.FirstVertex += VertexOffset;
				OutContours.Lines.Add(Line);
			}

			OutContours.Vertices.Append(Level.Vertices);
		}

		return EContourResult::Success;
	}

#pragma endregion
}
