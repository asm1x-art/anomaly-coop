#pragma once

#ifdef XRGAME_EXPORTS
#	include "ui/xrUIXmlParser.h"
#else // XRGAME_EXPORTS
#	include "xrUIXmlParser.h"
#	include "object_broker.h"
#endif // XRGAME_EXPORTS


//T_ID    - уникальный текстовый идентификатор (аттрибут id в XML файле)
//T_INDEX - уникальный числовой индекс 
//T_INIT -  класс где определена статическая InitXmlIdToIndex
//          функция инициализации file_str и tag_name

//структура хранит строковый id элемента 
//файл и позицию, где этот элемент находится
struct ITEM_DATA
{
	shared_str id;
	int index;
	int pos_in_file;
	CUIXml* _xml;
};

typedef xr_vector<ITEM_DATA> T_VECTOR;

void _destroy_item_data_vector_cont(T_VECTOR* vec);

#define TEMPLATE_SPECIALIZATION template<typename T_INIT>
#define CSXML_IdToIndex CXML_IdToIndex<T_INIT>

TEMPLATE_SPECIALIZATION
class CXML_IdToIndex
{
public:

private:
	static T_VECTOR* m_pItemDataVector;

protected:
	//имена xml файлов (разделенных запятой) из которых 
	//производить загрузку элементов
	static LPCSTR file_str;
	//имена тегов
	static LPCSTR tag_name;
public:
	CXML_IdToIndex();
	virtual ~CXML_IdToIndex();

	static void InitInternal();

	static const ITEM_DATA* GetById(const shared_str& str_id, bool no_assert = false);
	static const ITEM_DATA* GetByIndex(int index, bool no_assert = false);

	static const int IdToIndex(const shared_str& str_id, int default_index = T_INDEX(-1), bool no_assert = false)
	{
		const ITEM_DATA* item = GetById(str_id, no_assert);
		return item ? item->index : default_index;
	}

	static const shared_str IndexToId(int index, shared_str default_id = NULL, bool no_assert = false)
	{
		const ITEM_DATA* item = GetByIndex(index, no_assert);
		return item ? item->id : default_id;
	}

	static const int GetMaxIndex() { return m_pItemDataVector->size() - 1; }

	//удаление статичекого массива
	static void DeleteIdToIndexData();
};


TEMPLATE_SPECIALIZATION
typename T_VECTOR* CSXML_IdToIndex::m_pItemDataVector = NULL;

TEMPLATE_SPECIALIZATION
LPCSTR CSXML_IdToIndex::file_str = NULL;
TEMPLATE_SPECIALIZATION
LPCSTR CSXML_IdToIndex::tag_name = NULL;


TEMPLATE_SPECIALIZATION
CSXML_IdToIndex::CXML_IdToIndex()
{
}


TEMPLATE_SPECIALIZATION
CSXML_IdToIndex::~CXML_IdToIndex()
{
}


TEMPLATE_SPECIALIZATION
const typename ITEM_DATA* CSXML_IdToIndex::GetById(const shared_str& str_id, bool no_assert)
{
	T_INIT::InitXmlIdToIndex();
	T_VECTOR::iterator it = m_pItemDataVector->begin();

	for (; m_pItemDataVector->end() != it; ++it)
	{
		if ((*it).id == str_id)
			break;
	}

	if (m_pItemDataVector->end() == it)
	{
		int i = 0;
        Msg("item with id [%s] not found in files:", str_id.c_str());
		for (T_VECTOR::iterator it = m_pItemDataVector->begin(); m_pItemDataVector->end() != it; ++it, i++)
			Msg("[%d]=[%s]", i, *(*it).id);

		R_ASSERT3(no_assert, "item not found, id", str_id.c_str());
		return NULL;
	}

	return &(*it);
}

TEMPLATE_SPECIALIZATION
const typename ITEM_DATA* CSXML_IdToIndex::GetByIndex(int index, bool no_assert)
{
	if ((size_t)index >= m_pItemDataVector->size())
	{
		R_ASSERT3(no_assert, "item by index not found in files", file_str);
		return NULL;
	}
	return &(*m_pItemDataVector)[index];
}

TEMPLATE_SPECIALIZATION
void CSXML_IdToIndex::DeleteIdToIndexData()
{
	VERIFY(m_pItemDataVector);
	_destroy_item_data_vector_cont(m_pItemDataVector);

	xr_delete(m_pItemDataVector);
}

TEMPLATE_SPECIALIZATION
void CSXML_IdToIndex::InitInternal()
{
	VERIFY(!m_pItemDataVector);
	T_INIT::InitXmlIdToIndex();

	m_pItemDataVector = xr_new<T_VECTOR>();

	VERIFY(file_str);
	VERIFY(tag_name);

	string_path xml_file;
	int count = _GetItemCount(file_str);
	int index = 0;
	xr_set<const void*> ids; // the ids so far, as their shared strings
	for (int it = 0; it < count; ++it)
	{
		_GetItem(file_str, it, xml_file);

		CUIXml* uiXml = xr_new<CUIXml>();
		xr_string xml_file_full;
		xml_file_full = xml_file;
		xml_file_full += ".xml";
		uiXml->Load(CONFIG_PATH, "gameplay", xml_file_full.c_str());

		//общий список
		XML_NODE* root = uiXml->GetRoot();
		int items_num = uiXml->GetNodesNum(root, tag_name);

		// The items are walked node by node and their ids checked for duplicates in a set: reading item i by its index
		// walked i nodes, and the check compared with every earlier id, a shared_str made for each comparison (both
		// quadratic: ~8 s of the game's start went to the specific characters).
		XML_NODE* node = items_num ? uiXml->NavigateToNode(root, tag_name, 0) : NULL;
		for (int i = 0; i < items_num; ++i, node = root->IterateChildren(tag_name, node))
		{
			LPCSTR item_name = uiXml->ReadAttrib(node, "id", NULL);

			string256 buf;
			xr_sprintf(buf, "id for item don't set, number %d in %s", i, xml_file);
			R_ASSERT2(item_name, buf);

			shared_str id = item_name;
			const bool unique = ids.insert(id._get()).second;
			R_ASSERT3(unique, "duplicate item id", item_name);

			ITEM_DATA data;
			data.id = id;
			data.index = index;
			data.pos_in_file = i;
			//.				data.file_name		= xml_file;
			data._xml = uiXml;
			m_pItemDataVector->push_back(data);

			index++;
		}
		if (0 == items_num)
			delete_data(uiXml);
	}
}

#undef TEMPLATE_SPECIALIZATION
