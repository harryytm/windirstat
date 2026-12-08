// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#pragma once

struct SettingBinding;

enum class SettingCategory : uint8_t
{
    None,
    Scanning,
    DirectoryExclusions,
    FileExclusions,
    Performance,
    Prompts,
    Expert,
};

enum class SettingEffect : uint8_t
{
    None,
    ListStyle,
    TreeMapStyle,
    ReparsePoints,
    Rescan,
    RescanDuplicates,
};

enum class SettingValueType : uint8_t
{
    Other,
    Bool,
    Int,
};

struct EmptyDefault {};

struct SettingIntInfo
{
    SettingValueType type = SettingValueType::Other;
    int value = 0;
    int defaultValue = 0;
    int minValue = 0;
    int maxValue = 0;
};

struct SettingListInfo
{
    SettingCategory category = SettingCategory::None;
    std::wstring_view labelId;
    std::wstring_view detail;
    SettingEffect effect = SettingEffect::None;
    std::wstring_view choicesId;
    std::span<const std::wstring_view> choices;
    bool isPromptConfirmation = false;
};

class PersistedSetting
{
protected:

    static std::vector<PersistedSetting*>& GetPropertySet();
    std::wstring m_entry;
    std::wstring m_section;

public:

    virtual void ReadPersistedProperty() = 0;
    virtual void WritePersistedProperty() = 0;

    const std::wstring& Entry() const noexcept { return m_entry; }
    const std::wstring& Section() const noexcept { return m_section; }
    virtual const SettingBinding& Binding() const noexcept = 0;
    virtual SettingIntInfo GetIntInfo() const noexcept { return {}; }
    virtual void SetEditableInt(int) noexcept {}

    static std::span<PersistedSetting* const> GetAllProperties() { return GetPropertySet(); }

    PersistedSetting();
    virtual ~PersistedSetting();

    static void UseRegistryStorage() noexcept;
    static void UseIniStorage(std::wstring path);
    static void ReadPersistedProperties();
    static void WritePersistedProperties();
};

struct SettingBinding
{
    UINT controlId = 0;
    std::optional<int> selectionOffset;
    SettingListInfo list{};
};

constexpr SettingBinding CheckboxBind(UINT controlId, SettingListInfo list = {}) { return { controlId, {}, list }; }
constexpr SettingBinding TextBind(UINT controlId, SettingListInfo list = {}) { return { controlId, {}, list }; }
constexpr SettingBinding IntegerBind(UINT controlId, SettingListInfo list = {}) { return { controlId, {}, list }; }
constexpr SettingBinding SelectionBind(UINT controlId, int offset = 0, SettingListInfo list = {}) { return { controlId, offset, list }; }
constexpr SettingListInfo PromptConfirmation(std::wstring_view operationId, std::wstring_view detail = {})
{
    return { SettingCategory::Prompts, operationId, detail, SettingEffect::None, {}, {}, true };
}
constexpr SettingBinding ExpertBind(SettingEffect effect = SettingEffect::None)
{
    return { 0, {}, { SettingCategory::Expert, {}, {}, effect } };
}

template<typename T>
class Setting;

template<typename T>
struct SettingEdit
{
    Setting<T>& setting;
    T value{};
    bool Changed() const { return value != setting.Obj(); }
};

template <typename T = void>
class Setting final : public PersistedSetting
{
    T m_value{};
    [[msvc::no_unique_address]] std::conditional_t<std::same_as<T, bool> || std::same_as<T, int>, T, EmptyDefault> m_default{};
    T m_min{};
    T m_max{};
    const SettingBinding m_binding{};

public:

    T* Ptr() noexcept { return &m_value; }
    T& Obj() noexcept { return m_value; }
    const T& Default() const noexcept requires (std::same_as<T, bool> || std::same_as<T, int>) { return m_default; }
    const T& Min() const noexcept { return m_min; }
    const T& Max() const noexcept { return m_max; }
    const T& Obj() const noexcept { return m_value; }
    const SettingBinding& Bind() const noexcept { return m_binding; }
    const SettingBinding& Binding() const noexcept override { return m_binding; }

    SettingIntInfo GetIntInfo() const noexcept override
    {
        if constexpr (std::same_as<T, bool>)
            return { SettingValueType::Bool, m_value ? 1 : 0, m_default ? 1 : 0, 0, 1 };
        else if constexpr (std::same_as<T, int>)
            return { SettingValueType::Int, m_value, m_default, m_min, m_max };
        else
            return {};
    }

    void SetEditableInt(const int value) noexcept override
    {
        if constexpr (std::same_as<T, bool>) m_value = (value != 0);
        else if constexpr (std::same_as<T, int>) m_value = value;
    }

    // Member persistence read/write settings
    void ReadPersistedProperty() override;
    void WritePersistedProperty() override;

    // Implicit conversion back to T.
    operator const T& () noexcept { return m_value; }

    // Assignment updates only the value. The destination keeps its persistence keys and control binding.
    T& operator=(const T& other) noexcept { return m_value = other; }
    T& operator=(const Setting& other) noexcept { return m_value = other.m_value; }

    // Math operators
    T& operator++() noexcept { return ++m_value; }
    T& operator--() noexcept { return --m_value; }
    T operator++(int) noexcept { return m_value++; }
    T operator--(int) noexcept { return m_value--; }
    T& operator+=(const T& other) noexcept { return m_value += other; }
    T& operator-=(const T& other) noexcept { return m_value -= other; }
    T operator+(const T& other) noexcept { return m_value + other; }
    T operator-(const T& other) noexcept { return m_value - other; }
    T operator*(const T& other) noexcept { return m_value * other; }
    T operator/(const T& other) noexcept { return m_value / other; }

    // Forces identical type assignment
    template <typename T2> T2& operator=(const T2&) = delete;

    Setting(const std::wstring_view section, const std::wstring_view entry, T defaultValue = {},
        T checkMin = {}, T checkMax = {}, SettingBinding binding = {}) :
        m_value(std::move(defaultValue)), m_min(std::move(checkMin)), m_max(std::move(checkMax)), m_binding(binding)
    {
        if constexpr (std::same_as<T, bool> || std::same_as<T, int>) m_default = m_value;
        m_entry = entry;
        m_section = section;
    }

    Setting(const std::wstring_view section, const std::wstring_view entry, T defaultValue, SettingBinding binding) :
        Setting(section, entry, std::move(defaultValue), {}, {}, binding) {}

    // Default constructor (used by non-persisted properties)
    Setting() = default;
    ~Setting() override = default;

    // Keep each setting registered independently while transferring its editable values.
    Setting(Setting&& other) noexcept :
        Setting(other.m_section, other.m_entry, std::move(other.m_value), std::move(other.m_min),
            std::move(other.m_max), other.m_binding)
    {
        if constexpr (std::same_as<T, bool> || std::same_as<T, int>) m_default = other.m_default;
    }
};

template<typename T>
Setting<T>& ResolveBind(Setting<T>* setting) { return *setting; }

template<typename T, typename Owner>
Setting<T>& ResolveBind(Setting<T> Owner::* member, Owner& owner) { return owner.*member; }

// explicit instantiation declaration
extern template class Setting<int>;
extern template class Setting<bool>;
extern template class Setting<double>;
extern template class Setting<std::wstring>;
extern template class Setting<std::vector<std::wstring>>;
extern template class Setting<std::vector<int>>;
extern template class Setting<WINDOWPLACEMENT>;
extern template class Setting<RECT>;
extern template class Setting<COLORREF>;
