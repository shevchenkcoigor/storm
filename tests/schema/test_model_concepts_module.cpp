#include <gtest/gtest.h>
#include <meta>

import std;
import storm_orm_field_attr;
import storm_orm_indexes;       // UniqueIndex<> for the #1026 index-name model
import storm_orm_relation_meta; // many_to_many<> for the #738 junction-name model
import storm_orm_utilities;
import storm_orm_model_concepts;
// Deliberately NOT importing storm_orm_statements_base or storm: this TU proves the model-validation
// concepts live in a leaf that does not depend on the statement hub.

namespace {
    using namespace storm::orm::statements;
    using storm::meta::RefAction;

    // ── Accepted shapes ──────────────────────────────────────────────────────────
    struct SinglePk {
        [[= storm::meta::primary]] int id{};
        std::string                    name;
    };

    struct CompositePk {
        [[= storm::meta::primary_part]] int          tenant_id{};
        [[= storm::meta::primary_part]] std::int64_t entry_id{};
        int                                          payload{};
    };

    struct UuidPk {
        [[= storm::meta::primary]] storm::orm::utilities::UUID id{};
        std::string                                            title;
    };

    template <typename T>
    concept AllModelConcepts =
            ModelWithPrimaryKey<T> && PrimaryKeyType<T> && ModelStorageAnnotated<T> && ModelDurationRepValid<T> &&
            ModelFkPoliciesValid<T> && ModelAnnotationsValid<T> && ModelMaxLengthValid<T> && ModelPrimaryKeyValid<T> &&
            ModelTimestampPkValid<T> && ModelPrimaryKeyPartLimit<T> && ModelM2MJunctionNamesValid<T> &&
            ModelM2MNotSelfReferencing<T> && ModelIndexNamesValid<T> && ModelColumnNamesUnique<T> &&
            ModelM2MJunctionColumnsUnique<T>;

    static_assert(AllModelConcepts<SinglePk>, "single integer PK must satisfy every model concept");
    static_assert(AllModelConcepts<CompositePk>, "composite PK must satisfy every model concept");
    static_assert(AllModelConcepts<UuidPk>, "UUID PK must satisfy every model concept");

    // ── One rejection per concept ────────────────────────────────────────────────
    struct NoPk {
        int         id{};
        std::string name;
    };
    static_assert(!ModelWithPrimaryKey<NoPk>);

    struct FloatingPointPk {
        [[= storm::meta::primary]] double id{};
    };
    static_assert(!PrimaryKeyType<FloatingPointPk>);

    struct NullablePk {
        [[= storm::meta::primary]] std::optional<int> id;
    };
    static_assert(!ModelPrimaryKeyValid<NullablePk>);

    struct DoublePrimary {
        [[= storm::meta::primary]][[= storm::meta::primary_autoincrement]] int id{};
    };
    static_assert(!ModelAnnotationsValid<DoublePrimary>);

    struct BareUint64 {
        [[= storm::meta::primary]] int id{};
        std::uint64_t                  counter{};
    };
    static_assert(!ModelStorageAnnotated<BareUint64>);

    template <typename Rep> struct DurationOf {
        [[= storm::meta::primary]] int         id{};
        std::chrono::duration<Rep, std::milli> length;
    };
    template <typename Rep> struct OptionalDurationOf {
        [[= storm::meta::primary]] int                        id{};
        std::optional<std::chrono::duration<Rep, std::milli>> length;
    };
    template <typename Rep>
    concept DurationRepAccepted =
            ModelDurationRepValid<DurationOf<Rep>> && ModelDurationRepValid<OptionalDurationOf<Rep>>;
    template <typename Rep>
    concept DurationRepRejected =
            !ModelDurationRepValid<DurationOf<Rep>> && !ModelDurationRepValid<OptionalDurationOf<Rep>>;

    static_assert(DurationRepAccepted<double> && DurationRepAccepted<float>);
    static_assert(DurationRepAccepted<std::int64_t> && DurationRepAccepted<long long> && DurationRepAccepted<short>);
    static_assert(DurationRepAccepted<unsigned int>, "every value fits int64_t");
    static_assert(DurationRepRejected<long double>, "wider than the double a column stores");
    static_assert(DurationRepRejected<std::uint64_t>, "a count above INT64_MAX does not fit int64_t");
    static_assert(DurationRepRejected<unsigned long> && DurationRepRejected<unsigned long long>);
    static_assert(DurationRepRejected<__int128> && DurationRepRejected<bool>);

    struct FkTarget {
        [[= storm::meta::primary]] int id{};
    };
    struct SetNullNonNullable {
        [[= storm::meta::primary]] int                     id{};
        [[= storm::meta::fk<RefAction::SetNull>]] FkTarget owner;
    };
    static_assert(!ModelFkPoliciesValid<SetNullNonNullable>);

    struct MaxLengthOnNonText {
        [[= storm::meta::primary]] int       id{};
        [[= storm::meta::max_length<8>]] int age{};
    };
    static_assert(!ModelMaxLengthValid<MaxLengthOnNonText>);

    struct AutoStampedPk {
        [[= storm::meta::primary]][[= storm::meta::auto_update]] std::chrono::system_clock::time_point id{};
    };
    static_assert(!ModelTimestampPkValid<AutoStampedPk>);

    struct FivePartKey {
        [[= storm::meta::primary_part]] int a{};
        [[= storm::meta::primary_part]] int b{};
        [[= storm::meta::primary_part]] int c{};
        [[= storm::meta::primary_part]] int d{};
        [[= storm::meta::primary_part]] int e{};
    };
    static_assert(!ModelPrimaryKeyPartLimit<FivePartKey>);

    struct M2MTarget {
        [[= storm::meta::primary]] int id{};
    };
    struct CaseCollidingM2M {
        [[= storm::meta::primary]] int                           id{};
        [[= storm::meta::many_to_many<>]] std::vector<M2MTarget> Tags;
        [[= storm::meta::many_to_many<>]] std::vector<M2MTarget> tags;
    };
    static_assert(!ModelM2MJunctionNamesValid<CaseCollidingM2M>);

    struct SelfReferencingM2M {
        [[= storm::meta::primary]] int                                    id{};
        [[= storm::meta::many_to_many<>]] std::vector<SelfReferencingM2M> peers;
    };
    static_assert(!ModelM2MNotSelfReferencing<SelfReferencingM2M>);

    // "m2mowner_target" + "id" and "m2mowner" + the key part "target_id".
    struct M2MOwner_target {
        [[= storm::meta::primary]] int id{};
    };
    struct M2MOwner {
        [[= storm::meta::primary_part]] int                            region{};
        [[= storm::meta::primary_part]] int                            target_id{};
        [[= storm::meta::many_to_many<>]] std::vector<M2MOwner_target> targets;
    };
    static_assert(!ModelM2MJunctionColumnsUnique<M2MOwner>);

    struct IndexNameTwice {
        [[= storm::meta::primary]] int id{};
        [[= storm::meta::indexed]] int code{};
        using storm_indexes = std::tuple<storm::UniqueIndex<^^IndexNameTwice::code>>;
    };
    static_assert(!ModelIndexNamesValid<IndexNameTwice>);

    struct FkColumnCollision {
        [[= storm::meta::primary]] int   id{};
        [[= storm::meta::fk<>]] FkTarget owner;
        int                              owner_id{};
    };
    static_assert(!ModelColumnNamesUnique<FkColumnCollision>);
} // namespace

TEST(ModelConceptsModule, LeafModuleExposesModelConcepts) {
    EXPECT_TRUE(AllModelConcepts<SinglePk>);
}
